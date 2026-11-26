/*
 * capability.c -- microkernel-style capability-based object manager.
 *
 * All state lives in fixed tables owned by this layer. No dynamic allocation,
 * no threads, no signals, no filesystem access.
 *
 * Handle design
 * -------------
 * A handle is a globally unique, monotonically increasing token (a "generation"
 * serial), never a raw table index. Every capability instance that is ever
 * installed consumes exactly one token, and tokens are never reused. A handle is
 * meaningful only together with the task id it was handed to: resolution
 * searches that task's own capability table for a live slot carrying exactly
 * that token, so a handle minted for one task simply cannot resolve in another
 * task, and every handle that was ever revoked or invalidated stops resolving
 * forever -- even after the underlying table slot is recycled by a later create.
 */

#include <stddef.h>
#include <string.h>

#include "capability.h"

#define CAP_ALL_RIGHTS  (CAP_READ | CAP_WRITE | CAP_GRANT)
#define CAP_MAX_HANDLE  0x7FFFFFFFL

/* One slot of one task's capability table. */
typedef struct {
    int used;
    int handle;      /* unique token identifying this capability (0 = empty) */
    int blob;        /* blob slot this capability designates, -1 if none */
    int rights;      /* CAP_READ | CAP_WRITE | CAP_GRANT */
    int parent;      /* handle this capability was derived from, 0 if root */
} cap_slot_t;

typedef struct {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_t;

static int        g_task_used[CAP_MAX_TASKS];
static blob_t     g_blobs[CAP_MAX_BLOBS];
static cap_slot_t g_caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static unsigned long g_handle_seq;

/* ------------------------------------------------------------------ */
/* helpers                                                            */
/* ------------------------------------------------------------------ */

static int task_ok(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_task_used[task];
}

static void slot_clear(int t, int s)
{
    g_caps[t][s].used   = 0;
    g_caps[t][s].handle = 0;
    g_caps[t][s].blob   = -1;
    g_caps[t][s].rights = 0;
    g_caps[t][s].parent = 0;
}

static int slot_free(int t)
{
    int s;
    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_caps[t][s].used)
            return s;
    }
    return -1;
}

/* Mint a fresh, never-before-used handle token. */
static int handle_new(void)
{
    if (g_handle_seq >= CAP_MAX_HANDLE)
        return -1;
    g_handle_seq++;
    return (int)g_handle_seq;
}

/* Resolve (task, handle) to the capability slot it denotes.
 * Returns NULL when the handle is bad: unknown, revoked, invalidated, belonging
 * to a different task, or paired with a task that does not exist. */
static cap_slot_t *cap_lookup(int task, int handle)
{
    int s;

    if (!task_ok(task))
        return NULL;
    if (handle <= 0)
        return NULL;

    for (s = 0; s < CAP_MAX_CAPS; s++) {
        cap_slot_t *c = &g_caps[task][s];
        if (c->used && c->handle == handle)
            return c;
    }
    return NULL;
}

static int in_set(const int *set, int n, int h)
{
    int i;
    for (i = 0; i < n; i++) {
        if (set[i] == h)
            return 1;
    }
    return 0;
}

/* Invalidate every capability on blob slot `b`, in every task. */
static void invalidate_blob_caps(int b)
{
    int t, s;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            cap_slot_t *c = &g_caps[t][s];
            if (c->used && c->blob == b)
                slot_clear(t, s);
        }
    }
}

/* Shared range check for read/write.  Returns 1 if the requested range is
 * inside [0, size), 0 otherwise.  Overflow-safe. */
static int range_ok(unsigned long size, unsigned long off, unsigned long len)
{
    if (off > size)
        return 0;
    if (len > size - off)
        return 0;
    return 1;
}

/* ------------------------------------------------------------------ */
/* lifecycle                                                          */
/* ------------------------------------------------------------------ */

int cap_init(void)
{
    int i, j;

    for (i = 0; i < CAP_MAX_TASKS; i++) {
        g_task_used[i] = 0;
        for (j = 0; j < CAP_MAX_CAPS; j++)
            slot_clear(i, j);
    }
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        g_blobs[i].used  = 0;
        g_blobs[i].owner = -1;
        g_blobs[i].size  = 0;
        memset(g_blobs[i].data, 0, CAP_BLOB_BYTES);
    }
    g_handle_seq = 0;
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_task_used[t]) {
            int s;
            g_task_used[t] = 1;
            for (s = 0; s < CAP_MAX_CAPS; s++)
                slot_clear(t, s);
            return t;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* blobs                                                              */
/* ------------------------------------------------------------------ */

int cap_blob_create(int task, unsigned long bytes)
{
    int b, s, h;

    if (!task_ok(task))
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!g_blobs[b].used)
            break;
    }
    if (b == CAP_MAX_BLOBS)
        return -1;

    s = slot_free(task);
    if (s < 0)
        return -1;

    h = handle_new();
    if (h < 0)
        return -1;

    g_blobs[b].used  = 1;
    g_blobs[b].owner = task;
    g_blobs[b].size  = bytes;
    memset(g_blobs[b].data, 0, CAP_BLOB_BYTES);

    g_caps[task][s].used   = 1;
    g_caps[task][s].handle = h;
    g_caps[task][s].blob   = b;
    g_caps[task][s].rights = CAP_ALL_RIGHTS;
    g_caps[task][s].parent = 0;

    return h;
}

int cap_blob_destroy(int task, int handle)
{
    cap_slot_t *c = cap_lookup(task, handle);
    int b;

    if (c == NULL)
        return -CAP_EINVAL;

    b = c->blob;
    if (b < 0 || !g_blobs[b].used)
        return -CAP_EINVAL;

    if (g_blobs[b].owner != task)
        return -CAP_EPERM;

    /* Every capability on the blob, in every task, becomes a bad handle. */
    invalidate_blob_caps(b);

    g_blobs[b].used  = 0;
    g_blobs[b].owner = -1;
    g_blobs[b].size  = 0;

    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_slot_t *c = cap_lookup(task, handle);

    if (c == NULL || c->blob < 0 || !g_blobs[c->blob].used)
        return (unsigned long)-1;
    return g_blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_slot_t *c = cap_lookup(task, handle);

    if (c == NULL)
        return -1;
    return c->rights;
}

/* ------------------------------------------------------------------ */
/* byte access                                                        */
/* ------------------------------------------------------------------ */

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    cap_slot_t *c = cap_lookup(task, handle);
    blob_t *bl;

    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    if (c->blob < 0 || !g_blobs[c->blob].used)
        return -CAP_EINVAL;

    bl = &g_blobs[c->blob];

    if (!range_ok(bl->size, off, len))
        return -CAP_EFAULT;
    if (len == 0)
        return 0;                       /* transfers nothing, pointer untouched */
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, bl->data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    cap_slot_t *c = cap_lookup(task, handle);
    blob_t *bl;

    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    if (c->blob < 0 || !g_blobs[c->blob].used)
        return -CAP_EINVAL;

    bl = &g_blobs[c->blob];

    if (!range_ok(bl->size, off, len))
        return -CAP_EFAULT;
    if (len == 0)
        return 0;                       /* transfers nothing, pointer untouched */
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(bl->data + off, src, (size_t)len);
    return (long)len;
}

/* ------------------------------------------------------------------ */
/* grant / revoke                                                     */
/* ------------------------------------------------------------------ */

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_slot_t *c = cap_lookup(task, handle);
    int s, h;

    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if (c->blob < 0 || !g_blobs[c->blob].used)
        return -CAP_EINVAL;

    /* exactly a non-empty subset of the caller's rights, no foreign bits */
    if (rights == 0)
        return -CAP_EINVAL;
    if (rights & ~CAP_ALL_RIGHTS)
        return -CAP_EINVAL;
    if (rights & ~c->rights)
        return -CAP_EINVAL;

    if (!task_ok(to_task))
        return -CAP_EINVAL;

    s = slot_free(to_task);
    if (s < 0)
        return -CAP_ENOSPC;

    h = handle_new();
    if (h < 0)
        return -CAP_ENOSPC;

    g_caps[to_task][s].used   = 1;
    g_caps[to_task][s].handle = h;
    g_caps[to_task][s].blob   = c->blob;
    g_caps[to_task][s].rights = rights;
    g_caps[to_task][s].parent = handle;  /* lineage: derived from the caller's */

    return h;
}

int cap_revoke(int task, int handle)
{
    cap_slot_t *c = cap_lookup(task, handle);
    int set[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int n = 0;
    int changed, t, s;

    if (c == NULL)
        return -CAP_EINVAL;

    /*
     * Walk the lineage tree downward from `handle`, collecting every live
     * capability whose parent chain reaches it.  Nothing is freed until the
     * whole set is known, so the chains used by the walk stay intact.  Any
     * descendant of `handle` that is still live necessarily has all of its
     * intermediate ancestors live as well (a revoked ancestor would have taken
     * it along), so the walk sees the complete transitive closure.
     */
    set[n++] = handle;
    do {
        changed = 0;
        for (t = 0; t < CAP_MAX_TASKS; t++) {
            for (s = 0; s < CAP_MAX_CAPS; s++) {
                cap_slot_t *o = &g_caps[t][s];
                if (!o->used)
                    continue;
                if (in_set(set, n, o->handle))
                    continue;
                if (o->parent != 0 && in_set(set, n, o->parent)) {
                    set[n++] = o->handle;
                    changed = 1;
                }
            }
        }
    } while (changed);

    /* The named capability itself survives; every derived one does not. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            cap_slot_t *o = &g_caps[t][s];
            if (o->used && o->handle != handle && in_set(set, n, o->handle))
                slot_clear(t, s);
        }
    }

    return 0;
}
