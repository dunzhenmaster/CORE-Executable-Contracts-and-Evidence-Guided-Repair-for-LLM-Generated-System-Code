/*
 * capability.c -- microkernel-style capability-based object manager.
 *
 * Everything lives in fixed tables owned by this module; the system allocator is
 * never called, no threads/signals are used and nothing is written to the file
 * system.
 *
 * Handle model
 * ------------
 * A handle is a globally unique token minted from a monotonically increasing
 * counter and stored in exactly one capability slot of exactly one task.  It is
 * therefore *not* a raw table index: two tasks holding capabilities in the same
 * slot index get different handle values, a handle only ever resolves inside the
 * task it was minted for, and a handle value is never re-issued.  That makes
 * stale handles (revoked, invalidated by a blob destroy, or table slots reused
 * afterwards) unreachable by construction; they simply fail to resolve and are
 * reported as -CAP_EINVAL.
 *
 * Derivation
 * ----------
 * Each capability records the (task, slot) of the capability it was derived from
 * (its parent) or (-1, -1) for a root capability.  A live capability's ancestors
 * are always still live: slots are only released by cap_revoke (which releases
 * the whole derived subtree at the same time) and by cap_blob_destroy (which
 * invalidates every capability on the blob, so the subtree goes with it).  Hence
 * the stored parent identity can never dangle onto a recycled slot.
 */

#include "capability.h"

#include <string.h>

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

typedef struct {
    int in_use;          /* slot occupied? */
    int handle;          /* unique token handed to the caller */
    int blob;            /* blob table index */
    int rights;          /* rights the capability carries */
    int parent_task;     /* task owning the capability this one derives from */
    int parent_slot;     /* ... and its slot; both -1 for a root capability */
} cap_slot_t;

typedef struct {
    int in_use;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_slot_t;

static cap_slot_t g_caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static blob_slot_t g_blobs[CAP_MAX_BLOBS];
static int g_task_created[CAP_MAX_TASKS];
static int g_next_task;
static unsigned long g_next_handle;

/* ------------------------------------------------------------------ helpers */

static int valid_task(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_task_created[task];
}

/* Resolve a handle inside `task`'s own table.  A handle that is not present ---
 * because it belongs to another task, because it was revoked, invalidated or
 * because the tables were reused --- does not resolve. */
static cap_slot_t *cap_find(int task, int handle, int *out_task, int *out_slot)
{
    if (task < 0 || task >= CAP_MAX_TASKS) return 0;
    if (handle < 0) return 0;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        cap_slot_t *c = &g_caps[task][s];
        if (c->in_use && c->handle == handle) {
            if (out_task) *out_task = task;
            if (out_slot) *out_slot = s;
            return c;
        }
    }
    return 0;
}

static int cap_mint(int task, int slot, int blob, int rights, int pt, int ps)
{
    cap_slot_t *c = &g_caps[task][slot];
    c->in_use = 1;
    c->handle = (int)(++g_next_handle);
    c->blob = blob;
    c->rights = rights;
    c->parent_task = pt;
    c->parent_slot = ps;
    return c->handle;
}

/* Release the capability in (pt, ps) together with every capability derived from
 * it, directly or transitively, in every task. */
static void cap_revoke_subtree(int pt, int ps)
{
    int child_task[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int child_slot[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int n = 0;

    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            cap_slot_t *c = &g_caps[t][s];
            if (c->in_use && c->parent_task == pt && c->parent_slot == ps) {
                child_task[n] = t;
                child_slot[n] = s;
                n++;
            }
        }
    }

    for (int i = 0; i < n; i++) {
        cap_slot_t *c = &g_caps[child_task[i]][child_slot[i]];
        if (!c->in_use) continue;
        cap_revoke_subtree(child_task[i], child_slot[i]);
        c->in_use = 0;
    }
}

/* --------------------------------------------------------------- task/blob */

int cap_init(void)
{
    memset(g_caps, 0, sizeof g_caps);
    memset(g_blobs, 0, sizeof g_blobs);
    memset(g_task_created, 0, sizeof g_task_created);
    g_next_task = 0;
    /* g_next_handle is deliberately not reset: a handle value is never reissued,
     * so handles handed out before a re-init stay unusable. */
    return 0;
}

int cap_task_create(void)
{
    if (g_next_task >= CAP_MAX_TASKS) return -1;
    g_task_created[g_next_task] = 1;
    return g_next_task++;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (!valid_task(task)) return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES) return -1;

    int blobs = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!g_blobs[i].in_use) { blobs = i; break; }
    }
    if (blobs < 0) return -1;

    int slot = -1;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_caps[task][s].in_use) { slot = s; break; }
    }
    if (slot < 0) return -1;

    g_blobs[blobs].in_use = 1;
    g_blobs[blobs].owner = task;
    g_blobs[blobs].size = bytes;
    memset(g_blobs[blobs].data, 0, CAP_BLOB_BYTES);

    return cap_mint(task, slot, blobs, CAP_ALL_RIGHTS, -1, -1);
}

int cap_blob_destroy(int task, int handle)
{
    cap_slot_t *c = cap_find(task, handle, 0, 0);
    if (!c) return -CAP_EINVAL;

    int blob = c->blob;
    if (g_blobs[blob].owner != task) return -CAP_EPERM;

    /* Invalidate every capability on this blob, in every task.  Because handle
     * values are never reissued, the doomed handles stay bad forever, even once
     * the blob slot is recycled by a later create. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            if (g_caps[t][s].in_use && g_caps[t][s].blob == blob) {
                g_caps[t][s].in_use = 0;
            }
        }
    }
    g_blobs[blob].in_use = 0;
    g_blobs[blob].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_slot_t *c = cap_find(task, handle, 0, 0);
    if (!c) return (unsigned long)-1;
    return g_blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_slot_t *c = cap_find(task, handle, 0, 0);
    if (!c) return -1;
    return c->rights;
}

/* --------------------------------------------------------------- read/write */

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    cap_slot_t *c = cap_find(task, handle, 0, 0);
    if (!c) return -(long)CAP_EINVAL;
    if (!(c->rights & CAP_READ)) return -(long)CAP_EPERM;

    unsigned long size = g_blobs[c->blob].size;
    if (off > size) return -(long)CAP_EFAULT;
    if (len == 0) return 0;                 /* transfers nothing, pointer unused */
    if (len > size - off) return -(long)CAP_EFAULT;
    if (dst == 0) return -(long)CAP_EFAULT;

    memcpy(dst, g_blobs[c->blob].data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    cap_slot_t *c = cap_find(task, handle, 0, 0);
    if (!c) return -(long)CAP_EINVAL;
    if (!(c->rights & CAP_WRITE)) return -(long)CAP_EPERM;

    unsigned long size = g_blobs[c->blob].size;
    if (off > size) return -(long)CAP_EFAULT;
    if (len == 0) return 0;                 /* transfers nothing, pointer unused */
    if (len > size - off) return -(long)CAP_EFAULT;
    if (src == 0) return -(long)CAP_EFAULT;

    memcpy(g_blobs[c->blob].data + off, src, (size_t)len);
    return (long)len;
}

/* ------------------------------------------------------------ grant/revoke */

int cap_grant(int task, int handle, int to_task, int rights)
{
    if (!valid_task(to_task)) return -CAP_EINVAL;

    int from_task = -1, from_slot = -1;
    cap_slot_t *c = cap_find(task, handle, &from_task, &from_slot);
    if (!c) return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT)) return -CAP_EPERM;

    /* The requested rights must be a non-empty subset of the caller's. */
    if (rights == 0) return -CAP_EINVAL;
    if (rights & ~CAP_ALL_RIGHTS) return -CAP_EINVAL;
    if (rights & ~c->rights) return -CAP_EINVAL;

    int slot = -1;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_caps[to_task][s].in_use) { slot = s; break; }
    }
    if (slot < 0) return -CAP_ENOSPC;

    return cap_mint(to_task, slot, c->blob, rights, from_task, from_slot);
}

int cap_revoke(int task, int handle)
{
    int slot = -1;
    cap_slot_t *c = cap_find(task, handle, 0, &slot);
    if (!c) return -CAP_EINVAL;

    cap_revoke_subtree(task, slot);         /* the given capability survives */
    return 0;
}
