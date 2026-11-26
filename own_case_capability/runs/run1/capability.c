/*
 * capability.c - capability-based object manager.
 *
 * Single-file implementation of capability.h. All bookkeeping lives in fixed
 * static tables; no allocator, no threads, no signals, no filesystem.
 *
 * Handle model
 * ------------
 * A handle is an opaque token that encodes (task, slot, generation):
 *
 *      handle = ((task * CAP_MAX_CAPS + slot) << 16) | generation
 *
 * The task id is baked into the token, so a handle minted for one task is
 * rejected as -CAP_EINVAL when used with any other task id, even if that other
 * task holds a capability in the very same slot. The generation is bumped every
 * time a slot is (re)installed, so a token stays dead across slot reuse: a blob
 * slot or capability slot recycled by a later call can never resurrect an old
 * handle value. Generation 0 is never issued (first install yields 1).
 *
 * Derivation tree
 * ---------------
 * Each capability records the identity (task, slot, generation) of the
 * capability it was derived from (-1 for a root capability created by
 * cap_blob_create). cap_revoke walks that parent relation to a fixed point and
 * invalidates every transitive descendant, in every task; the capability the
 * caller named survives.
 */

#include "capability.h"

#include <string.h>

typedef struct {
    int valid;
    int blob;              /* blob table index, or -1 */
    int rights;            /* CAP_READ | CAP_WRITE | CAP_GRANT */
    int gen;               /* 1..0xFFFF, persists across invalidation */
    int parent_task;       /* -1 for a root capability */
    int parent_slot;
    int parent_gen;
} cap_entry;

typedef struct {
    int used;
    int owner;             /* owning task id */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_entry;

static cap_entry caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static blob_entry blobs[CAP_MAX_BLOBS];
static int task_used[CAP_MAX_TASKS];

/* Scratch space for the revocation fixed point (single-threaded layer). */
static int rev_mark[CAP_MAX_TASKS * CAP_MAX_CAPS];
static int rev_mark_gen[CAP_MAX_TASKS * CAP_MAX_CAPS];

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

static int task_exists(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && task_used[task];
}

static int encode(int task, int slot, int gen)
{
    return ((task * CAP_MAX_CAPS + slot) << 16) | (gen & 0xFFFF);
}

/*
 * Resolve a handle in the context of `task`. Returns NULL for anything that is
 * not exactly this task's currently installed capability: negative value, a
 * token minted for another task, a stale generation, or a dead slot.
 */
static cap_entry *lookup(int task, int handle, int *slot_out)
{
    int idx, gen, t, s;
    cap_entry *e;

    if (handle < 0)
        return NULL;
    idx = handle >> 16;
    gen = handle & 0xFFFF;
    if (gen == 0)
        return NULL;
    if (idx < 0 || idx >= CAP_MAX_TASKS * CAP_MAX_CAPS)
        return NULL;
    t = idx / CAP_MAX_CAPS;
    s = idx % CAP_MAX_CAPS;
    if (t != task || !task_exists(t))
        return NULL;
    e = &caps[t][s];
    if (!e->valid || e->gen != gen)
        return NULL;
    if (slot_out != NULL)
        *slot_out = s;
    return e;
}

static void invalidate(int t, int s)
{
    cap_entry *e = &caps[t][s];

    e->valid = 0;
    e->blob = -1;
    e->rights = 0;
    e->parent_task = -1;
    e->parent_slot = -1;
    e->parent_gen = 0;
}

static int install(int task, int blob, int rights, int p_task, int p_slot, int p_gen)
{
    int s;
    cap_entry *e;
    int gen;

    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!caps[task][s].valid)
            break;
    }
    if (s == CAP_MAX_CAPS)
        return -1;

    e = &caps[task][s];
    gen = e->gen + 1;
    if (gen > 0xFFFF)
        gen = 1;
    e->gen = gen;
    e->valid = 1;
    e->blob = blob;
    e->rights = rights;
    e->parent_task = p_task;
    e->parent_slot = p_slot;
    e->parent_gen = p_gen;
    return encode(task, s, gen);
}

int cap_init(void)
{
    memset(caps, 0, sizeof(caps));
    memset(blobs, 0, sizeof(blobs));
    memset(task_used, 0, sizeof(task_used));
    memset(rev_mark, 0, sizeof(rev_mark));
    memset(rev_mark_gen, 0, sizeof(rev_mark_gen));
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_used[t]) {
            task_used[t] = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b, s;
    blob_entry *blob;
    int handle;

    if (!task_exists(task))
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!blobs[b].used)
            break;
    }
    if (b == CAP_MAX_BLOBS)
        return -1;
    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!caps[task][s].valid)
            break;
    }
    if (s == CAP_MAX_CAPS)
        return -1;

    blob = &blobs[b];
    blob->used = 1;
    blob->owner = task;
    blob->size = bytes;
    /* initial bytes are unspecified; leave them as they are */

    handle = install(task, b, CAP_ALL_RIGHTS, -1, -1, 0);
    if (handle < 0) {
        blob->used = 0;
        blob->owner = -1;
        blob->size = 0;
        return -1;
    }
    return handle;
}

int cap_blob_destroy(int task, int handle)
{
    int b, t, s;
    cap_entry *c;

    c = lookup(task, handle, NULL);
    if (c == NULL)
        return -CAP_EINVAL;

    b = c->blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !blobs[b].used)
        return -CAP_EINVAL;
    if (blobs[b].owner != task)
        return -CAP_EPERM;

    /* every capability on that blob, in every task, dies */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].valid && caps[t][s].blob == b)
                invalidate(t, s);
        }
    }
    blobs[b].used = 0;
    blobs[b].owner = -1;
    blobs[b].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_entry *c = lookup(task, handle, NULL);

    if (c == NULL)
        return (unsigned long)-1;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS || !blobs[c->blob].used)
        return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_entry *c = lookup(task, handle, NULL);

    if (c == NULL)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    cap_entry *c = lookup(task, handle, NULL);
    blob_entry *blob;

    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS || !blobs[c->blob].used)
        return -CAP_EINVAL;
    blob = &blobs[c->blob];

    if (off > blob->size)
        return -CAP_EFAULT;
    if (len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, blob->data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    cap_entry *c = lookup(task, handle, NULL);
    blob_entry *blob;

    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS || !blobs[c->blob].used)
        return -CAP_EINVAL;
    blob = &blobs[c->blob];

    if (off > blob->size)
        return -CAP_EFAULT;
    if (len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(blob->data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_entry *c;
    int slot;
    int child;

    if (!task_exists(to_task))
        return -CAP_EINVAL;

    /*
     * Rights are validated before authority: an empty request or one naming
     * undefined bits is a bad argument, not a refusal of authority.
     */
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;

    c = lookup(task, handle, &slot);
    if (c == NULL)
        return -CAP_EINVAL;

    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    child = install(to_task, c->blob, rights, task, slot, c->gen);
    if (child < 0)
        return -CAP_ENOSPC;
    return child;
}

int cap_revoke(int task, int handle)
{
    int slot = 0;
    cap_entry *c = lookup(task, handle, &slot);
    int idx, t, s, changed;

    if (c == NULL)
        return -CAP_EINVAL;

    memset(rev_mark, 0, sizeof(rev_mark));
    memset(rev_mark_gen, 0, sizeof(rev_mark_gen));

    idx = task * CAP_MAX_CAPS + slot;
    rev_mark[idx] = 1;
    rev_mark_gen[idx] = c->gen;

    /* Transitive closure over the parent relation, to a fixed point. */
    do {
        changed = 0;
        for (t = 0; t < CAP_MAX_TASKS; t++) {
            for (s = 0; s < CAP_MAX_CAPS; s++) {
                cap_entry *e = &caps[t][s];
                int eidx = t * CAP_MAX_CAPS + s;
                int pidx;

                if (!e->valid || rev_mark[eidx])
                    continue;
                if (e->parent_task < 0)
                    continue;
                pidx = e->parent_task * CAP_MAX_CAPS + e->parent_slot;
                if (rev_mark[pidx] && rev_mark_gen[pidx] == e->parent_gen) {
                    rev_mark[eidx] = 1;
                    rev_mark_gen[eidx] = e->gen;
                    changed = 1;
                }
            }
        }
    } while (changed);

    /* The named capability itself survives; all its descendants do not. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            int eidx = t * CAP_MAX_CAPS + s;

            if (t == task && s == slot)
                continue;
            if (rev_mark[eidx] && caps[t][s].gen == rev_mark_gen[eidx])
                invalidate(t, s);
        }
    }
    return 0;
}
