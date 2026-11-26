#include "capability.h"

#include <string.h>

/*
 * Capability-based object manager.
 *
 * All bookkeeping lives in fixed static tables owned by this file; there is no
 * dynamic allocation, no threading and no signal use.
 *
 * Handles
 * -------
 * A handle is a token that packs three fields:
 *
 *      [ generation | task id | slot ]      (high bits -> low bits)
 *
 * - `slot` selects a capability slot inside the task's own table.
 * - `task` records which task the capability belongs to, so a handle handed to
 *   the wrong task never resolves, even if that other task has a capability in
 *   the same slot.
 * - `generation` is a globally monotonic counter bumped on every installation.
 *   Slot reuse therefore yields a different handle value, and a handle that was
 *   invalidated (revoked, or whose blob was destroyed) can never be resurrected
 *   by a later create that reuses the slot: the stored generation no longer
 *   matches the one carried by the stale handle.
 *
 * Generation is never reset, not even by cap_init(), so handles from before a
 * re-initialisation stay unusable.
 */

#define CAP_SLOT_BITS 3
#define CAP_TASK_BITS 3
#define CAP_GEN_BITS  24

#define CAP_SLOT_MASK ((1 << CAP_SLOT_BITS) - 1)
#define CAP_TASK_MASK ((1 << CAP_TASK_BITS) - 1)
#define CAP_GEN_MAX   ((1UL << CAP_GEN_BITS) - 1UL)

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

/* The handle layout must be able to hold every table index. */
typedef char cap_assert_slots[(CAP_MAX_CAPS <= (1 << CAP_SLOT_BITS)) ? 1 : -1];
typedef char cap_assert_tasks[(CAP_MAX_TASKS <= (1 << CAP_TASK_BITS)) ? 1 : -1];

struct cap_entry {
    int used;             /* slot occupied? */
    unsigned long gen;    /* generation encoded in the handle of this cap */
    int blob;             /* blob index this cap designates */
    int rights;           /* rights held */
    int parent;           /* handle this cap was derived from, or -1 for a root */
};

struct blob_entry {
    int used;
    int owner;            /* task that created (and only may destroy) it */
    unsigned long size;   /* usable bytes, 1 .. CAP_BLOB_BYTES */
    unsigned char data[CAP_BLOB_BYTES];
};

static struct cap_entry caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static struct blob_entry blobs[CAP_MAX_BLOBS];
static int task_used[CAP_MAX_TASKS];
static unsigned long next_gen = 1;   /* monotonic, deliberately not reset */

/* ------------------------------------------------------------------ helpers */

static int decode_handle(int handle, int *task, int *slot, unsigned long *gen)
{
    if (handle < 0) return 0;
    *slot = handle & CAP_SLOT_MASK;
    *task = (handle >> CAP_SLOT_BITS) & CAP_TASK_MASK;
    *gen = (unsigned long)(handle >> (CAP_SLOT_BITS + CAP_TASK_BITS));
    return *gen != 0 && *task < CAP_MAX_TASKS && *slot < CAP_MAX_CAPS;
}

/* Resolve a handle in a task's table. NULL when the handle is bad: malformed,
 * stale (revoked / blob destroyed / slot reused), or belonging to another task. */
static struct cap_entry *cap_lookup(int task, int handle)
{
    int t, s;
    unsigned long g;
    struct cap_entry *e;

    if (task < 0 || task >= CAP_MAX_TASKS) return NULL;
    if (!decode_handle(handle, &t, &s, &g)) return NULL;
    if (t != task) return NULL;

    e = &caps[t][s];
    if (!e->used || e->gen != g) return NULL;
    if (e->blob < 0 || e->blob >= CAP_MAX_BLOBS) return NULL;
    if (!blobs[e->blob].used) return NULL;
    return e;
}

static struct blob_entry *cap_blob_of(int task, int handle)
{
    struct cap_entry *e = cap_lookup(task, handle);
    if (e == NULL) return NULL;
    return &blobs[e->blob];
}

static void cap_free(struct cap_entry *e)
{
    e->used = 0;
    e->gen = 0;
    e->parent = -1;
    e->blob = -1;
    e->rights = 0;
}

/* Install a capability, returning its handle or -CAP_ENOSPC. */
static int cap_install(int task, int blob, int rights, int parent_handle)
{
    int s;
    unsigned long g;
    struct cap_entry *e;

    if (task < 0 || task >= CAP_MAX_TASKS) return -CAP_EINVAL;

    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (!caps[task][s].used) break;
    if (s == CAP_MAX_CAPS) return -CAP_ENOSPC;

    g = next_gen++;
    if (next_gen > CAP_GEN_MAX) next_gen = 1;
    if (g == 0) g = next_gen++;

    e = &caps[task][s];
    e->used = 1;
    e->gen = g;
    e->blob = blob;
    e->rights = rights;
    e->parent = parent_handle;

    return (int)((g << (CAP_SLOT_BITS + CAP_TASK_BITS)) |
                 ((unsigned long)task << CAP_SLOT_BITS) | (unsigned long)s);
}

/* Is the capability in (task, slot) derived, directly or transitively, from the
 * capability whose handle is `ancestor`? The ancestor itself is not counted. */
static int cap_is_descendant(int task, int slot, int ancestor)
{
    struct cap_entry *e;
    int depth;

    if (task < 0 || task >= CAP_MAX_TASKS) return 0;
    if (slot < 0 || slot >= CAP_MAX_CAPS) return 0;

    e = &caps[task][slot];
    for (depth = 0; depth < CAP_MAX_TASKS * CAP_MAX_CAPS + 1; depth++) {
        int pt, ps;
        unsigned long pg;

        if (!e->used || e->parent < 0) return 0;

        if (!decode_handle(e->parent, &pt, &ps, &pg)) return 0;
        if (e->parent == ancestor) return 1;

        /* Follow the link only while it still points at a live capability. */
        if (!caps[pt][ps].used || caps[pt][ps].gen != pg) return 0;
        e = &caps[pt][ps];
    }
    return 0;
}

/* -------------------------------------------------------------------- API */

int cap_init(void)
{
    int t, s;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        task_used[t] = 0;
        for (s = 0; s < CAP_MAX_CAPS; s++) cap_free(&caps[t][s]);
    }
    for (s = 0; s < CAP_MAX_BLOBS; s++) {
        blobs[s].used = 0;
        blobs[s].owner = -1;
        blobs[s].size = 0;
    }
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_used[t]) {
            int s;
            task_used[t] = 1;
            for (s = 0; s < CAP_MAX_CAPS; s++) cap_free(&caps[t][s]);
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int i, h;

    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task]) return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES) return -1;

    for (i = 0; i < CAP_MAX_BLOBS; i++)
        if (!blobs[i].used) break;
    if (i == CAP_MAX_BLOBS) return -1;

    /* The owner's capability needs a free slot too. */
    h = cap_install(task, i, CAP_ALL_RIGHTS, -1);
    if (h < 0) return -1;

    blobs[i].used = 1;
    blobs[i].owner = task;
    blobs[i].size = bytes;
    memset(blobs[i].data, 0, CAP_BLOB_BYTES);
    return h;
}

int cap_blob_destroy(int task, int handle)
{
    struct cap_entry *e;
    struct blob_entry *b;
    int t, s, blob_index;

    e = cap_lookup(task, handle);
    if (e == NULL) return -CAP_EINVAL;

    blob_index = e->blob;
    b = &blobs[blob_index];
    if (b->owner != task) return -CAP_EPERM;   /* not mine to destroy */

    /* Invalidate every capability on this blob, in every task.  Capture the
     * blob index first: freeing a capability clears its `blob` field, and the
     * owner's own capability (which `e` points at) may be freed by this very
     * loop.  Reading e->blob after that would stop the scan early and leave
     * other tasks' capabilities alive, resurrecting them when the blob slot is
     * reused. */
    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (s = 0; s < CAP_MAX_CAPS; s++)
            if (caps[t][s].used && caps[t][s].blob == blob_index)
                cap_free(&caps[t][s]);

    b->used = 0;
    b->owner = -1;
    b->size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct blob_entry *b = cap_blob_of(task, handle);

    if (b == NULL) return (unsigned long)-1;
    return b->size;
}

int cap_rights(int task, int handle)
{
    struct cap_entry *e = cap_lookup(task, handle);

    if (e == NULL) return -1;
    return e->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    struct cap_entry *e = cap_lookup(task, handle);
    struct blob_entry *b;

    if (e == NULL) return -CAP_EINVAL;
    if (!(e->rights & CAP_READ)) return -CAP_EPERM;

    b = &blobs[e->blob];
    if (off > b->size || len > b->size - off) return -CAP_EFAULT;
    if (len == 0) return 0;                    /* transfers nothing, no pointer use */
    if (dst == NULL) return -CAP_EFAULT;

    memcpy(dst, b->data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    struct cap_entry *e = cap_lookup(task, handle);
    struct blob_entry *b;

    if (e == NULL) return -CAP_EINVAL;
    if (!(e->rights & CAP_WRITE)) return -CAP_EPERM;

    b = &blobs[e->blob];
    if (off > b->size || len > b->size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (src == NULL) return -CAP_EFAULT;

    memcpy(b->data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct cap_entry *e;
    int h;

    e = cap_lookup(task, handle);
    if (e == NULL) return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !task_used[to_task])
        return -CAP_EINVAL;

    /* Empty or undefined rights: a bad argument, whatever else is true. */
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0) return -CAP_EINVAL;

    /* Refusals of authority. */
    if (!(e->rights & CAP_GRANT)) return -CAP_EPERM;
    if ((rights & ~e->rights) != 0) return -CAP_EPERM;

    h = cap_install(to_task, e->blob, rights, handle);
    return h;
}

int cap_revoke(int task, int handle)
{
    struct cap_entry *e;
    char doomed[CAP_MAX_TASKS][CAP_MAX_CAPS];
    int t, s;

    e = cap_lookup(task, handle);
    if (e == NULL) return -CAP_EINVAL;

    /* Two passes: decide first, free afterwards. Freeing a capability breaks
     * the parent link that its own descendants are found through, so all of
     * them must be identified while the derivation tree is still intact. */
    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            doomed[t][s] = 0;
            if (caps[t][s].used && &caps[t][s] != e &&
                cap_is_descendant(t, s, handle))
                doomed[t][s] = 1;
        }

    /* The capability named survives; everything derived from it does not. */
    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (s = 0; s < CAP_MAX_CAPS; s++)
            if (doomed[t][s]) cap_free(&caps[t][s]);

    return 0;
}
