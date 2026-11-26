/*
 * capability.c - capability-based object manager (microkernel style).
 *
 * Single translation unit, self-contained. No dynamic allocation, no threads,
 * no signals, no filesystem. All bookkeeping lives in fixed statics.
 *
 * Handle representation
 * ---------------------
 * A handle is opaque to the caller and task-local: a handle designates a slot
 * of the calling task's capability table. Internally it packs a slot index
 * (low 3 bits) and a per-slot generation counter (remaining high bits), as
 * (gen << 3) | slot. Every time a slot is installed or invalidated its
 * generation is bumped, so a handle value is usable only while it still names
 * the exact live incarnation of that slot. Consequently an invalidated or
 * revoked handle stays unusable even after the slot is recycled by a later
 * create/grant (the stale generation no longer matches).
 */

#include "capability.h"

#include <string.h>

#define SLOT_BITS   3
#define SLOT_MASK   ((1 << SLOT_BITS) - 1)
#define TOTAL_SLOTS (CAP_MAX_TASKS * CAP_MAX_CAPS)
#define ALL_RIGHTS  (CAP_READ | CAP_WRITE | CAP_GRANT)

/* One capability slot in a task's capability table. */
typedef struct {
    int used;
    int gen;             /* bumped on install and on invalidation */
    int blob;            /* blob index this capability refers to */
    int rights;          /* CAP_READ | CAP_WRITE | CAP_GRANT subset */
    int parent_task;     /* -1 for a root capability (installed by create) */
    int parent_slot;
    int parent_gen;      /* generation of the parent slot at derive time */
} cap_slot;

typedef struct {
    int used;
    int owner;           /* task that created (and may destroy) the blob */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_obj;

static int      task_used[CAP_MAX_TASKS];
static cap_slot caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static blob_obj blobs[CAP_MAX_BLOBS];

static int handle_encode(int slot, int gen)
{
    return (gen << SLOT_BITS) | (slot & SLOT_MASK);
}

/* Resolve a task-local handle to its live slot. Returns NULL when the task,
 * the slot or the generation is not valid. */
static cap_slot *handle_resolve(int task, int handle, int *out_slot)
{
    int slot, gen;
    cap_slot *c;

    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task]) return NULL;
    if (handle < 0) return NULL;

    slot = handle & SLOT_MASK;
    gen  = handle >> SLOT_BITS;
    if (gen == 0) return NULL;               /* 0 is never a live generation */
    if (slot >= CAP_MAX_CAPS) return NULL;

    c = &caps[task][slot];
    if (!c->used || c->gen != gen) return NULL;

    if (out_slot) *out_slot = slot;
    return c;
}

static void slot_bump_gen(cap_slot *c)
{
    c->gen++;
    if (c->gen <= 0) c->gen = 1;             /* keep generations positive */
}

static void slot_invalidate(cap_slot *c)
{
    c->used = 0;
    c->blob = -1;
    c->rights = 0;
    c->parent_task = -1;
    c->parent_slot = -1;
    c->parent_gen = 0;
    slot_bump_gen(c);
}

/* Install a capability into `task`'s table, derived from the given parent
 * (parent_task < 0 means a root capability). Returns the handle, or a negative
 * -CAP_* code. */
static int slot_install(int task, int blob, int rights,
                        int parent_task, int parent_slot, int parent_gen)
{
    int slot;
    cap_slot *c;

    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task]) return -CAP_EINVAL;

    for (slot = 0; slot < CAP_MAX_CAPS; slot++) {
        if (!caps[task][slot].used) break;
    }
    if (slot == CAP_MAX_CAPS) return -CAP_ENOSPC;

    c = &caps[task][slot];
    if (c->gen == 0) c->gen = 1;             /* first use of this slot */
    c->used = 1;
    c->blob = blob;
    c->rights = rights;
    c->parent_task = parent_task;
    c->parent_slot = parent_slot;
    c->parent_gen = parent_gen;

    return handle_encode(slot, c->gen);
}

/* True when caps[t][s] descends, directly or transitively, from the root
 * capability identified by (rtask, rslot, rgen). A broken ancestor chain means
 * the ancestor was already invalidated, so the descendant is not counted. */
static int descends_from(int t, int s, int rtask, int rslot, int rgen)
{
    cap_slot *c = &caps[t][s];
    int pt = c->parent_task;
    int ps = c->parent_slot;
    int pg = c->parent_gen;
    int i;

    for (i = 0; i <= TOTAL_SLOTS; i++) {
        if (pt < 0) return 0;                        /* reached a root */
        if (pt == rtask && ps == rslot && pg == rgen) return 1;
        if (pt >= CAP_MAX_TASKS || ps < 0 || ps >= CAP_MAX_CAPS) return 0;
        {
            cap_slot *p = &caps[pt][ps];
            if (!p->used || p->gen != pg) return 0;  /* chain broken */
            pt = p->parent_task;
            ps = p->parent_slot;
            pg = p->parent_gen;
        }
    }
    return 0;
}

int cap_init(void)
{
    int t, s, b;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        task_used[t] = 0;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            cap_slot *c = &caps[t][s];
            c->used = 0;
            c->gen = 0;
            c->blob = -1;
            c->rights = 0;
            c->parent_task = -1;
            c->parent_slot = -1;
            c->parent_gen = 0;
        }
    }
    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        blobs[b].used = 0;
        blobs[b].owner = -1;
        blobs[b].size = 0;
    }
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
    int b, handle;

    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task]) return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES) return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!blobs[b].used) break;
    }
    if (b == CAP_MAX_BLOBS) return -1;

    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;

    handle = slot_install(task, b, ALL_RIGHTS, -1, -1, 0);
    if (handle < 0) {
        blobs[b].used = 0;                    /* roll back */
        blobs[b].owner = -1;
        blobs[b].size = 0;
        return -1;
    }
    return handle;
}

int cap_blob_destroy(int task, int handle)
{
    cap_slot *c;
    int b, t, s;

    c = handle_resolve(task, handle, NULL);
    if (!c) return -CAP_EINVAL;

    b = c->blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !blobs[b].used) return -CAP_EINVAL;
    if (blobs[b].owner != task) return -CAP_EPERM;    /* only owner may destroy */

    /* Invalidate every capability on this blob, in every task. The generations
     * of the affected slots advance, so the old handle values stay unusable. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            cap_slot *x = &caps[t][s];
            if (x->used && x->blob == b) slot_invalidate(x);
        }
    }
    blobs[b].used = 0;
    blobs[b].owner = -1;
    blobs[b].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_slot *c = handle_resolve(task, handle, NULL);
    int b;

    if (!c) return (unsigned long)-1;
    b = c->blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !blobs[b].used) return (unsigned long)-1;
    return blobs[b].size;
}

int cap_rights(int task, int handle)
{
    cap_slot *c = handle_resolve(task, handle, NULL);
    if (!c) return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    cap_slot *c = handle_resolve(task, handle, NULL);
    int b;

    if (!c) return -CAP_EINVAL;
    if (!(c->rights & CAP_READ)) return -CAP_EPERM;

    b = c->blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !blobs[b].used) return -CAP_EINVAL;

    if (len == 0) return 0;                       /* nothing transferred */
    if (dst == NULL) return -CAP_EFAULT;
    if (off > blobs[b].size || len > blobs[b].size - off) return -CAP_EFAULT;

    memcpy(dst, &blobs[b].data[off], (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    cap_slot *c = handle_resolve(task, handle, NULL);
    int b;

    if (!c) return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE)) return -CAP_EPERM;

    b = c->blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !blobs[b].used) return -CAP_EINVAL;

    if (len == 0) return 0;
    if (src == NULL) return -CAP_EFAULT;
    if (off > blobs[b].size || len > blobs[b].size - off) return -CAP_EFAULT;

    memcpy(&blobs[b].data[off], src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_slot *c;
    int slot;

    c = handle_resolve(task, handle, &slot);
    if (!c) return -CAP_EINVAL;

    if (rights & ~ALL_RIGHTS) return -CAP_EINVAL;          /* unknown bits */
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !task_used[to_task])
        return -CAP_EINVAL;

    if (!(c->rights & CAP_GRANT)) return -CAP_EPERM;       /* needs CAP_GRANT */
    if (rights & ~c->rights) return -CAP_EPERM;            /* cannot amplify */

    return slot_install(to_task, c->blob, rights, task, slot, c->gen);
}

int cap_revoke(int task, int handle)
{
    cap_slot *c;
    int slot, t, s, n, i;
    int kto[TOTAL_SLOTS];
    int kts[TOTAL_SLOTS];

    c = handle_resolve(task, handle, &slot);
    if (!c) return -CAP_EINVAL;

    /* Collect first, invalidate after: the ancestor chains must stay intact
     * while every candidate is examined. */
    n = 0;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (!caps[t][s].used) continue;
            if (t == task && s == slot) continue;          /* root survives */
            if (descends_from(t, s, task, slot, c->gen)) {
                kto[n] = t;
                kts[n] = s;
                n++;
            }
        }
    }

    for (i = 0; i < n; i++) slot_invalidate(&caps[kto[i]][kts[i]]);
    return 0;
}
