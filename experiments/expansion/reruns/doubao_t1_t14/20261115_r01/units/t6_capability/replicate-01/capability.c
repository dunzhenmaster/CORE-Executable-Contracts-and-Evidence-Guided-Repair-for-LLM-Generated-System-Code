#include <string.h>

#include "capability.h"

/*
 * Fixed-table capability manager.
 *
 * State layout
 * ------------
 *   tasks[]  - CAP_MAX_TASKS principals, each owning a table of CAP_MAX_CAPS
 *              capability slots.
 *   blobs[]  - CAP_MAX_BLOBS byte buffers, each with an owning task and a size.
 *
 * Handles are opaque tokens, never raw indices: a handle packs the owning task
 * id, the capability slot index and a per-slot generation counter. Validating a
 * handle therefore proves (a) it belongs to the task presenting it and (b) the
 * slot has not been recycled since the handle was issued. Releasing a slot bumps
 * its generation, so a revoked or invalidated handle stays a bad handle forever
 * even when the slot (or a blob slot) is reused later.
 *
 * Revocation
 * ----------
 * Every granted capability records the identity (task, slot, generation) of the
 * capability it was derived from. cap_revoke() walks those parent links to find
 * every transitive descendant, in every task, and releases those slots; the
 * capability named by the argument is itself left intact.
 */

#define SLOT_BITS 3                      /* CAP_MAX_CAPS  == 8 */
#define TASK_BITS 3                      /* CAP_MAX_TASKS <= 8 */
#define SLOT_MASK ((1 << SLOT_BITS) - 1)
#define TASK_MASK ((1 << TASK_BITS) - 1)
#define GEN_SHIFT (SLOT_BITS + TASK_BITS)

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define VALID_RIGHTS(rights) (((rights) & ~ALL_RIGHTS) == 0 && (rights) != 0)

struct cap_slot {
    int used;
    int gen;                 /* generation encoded in outstanding handles */
    int blob;                /* index into blobs[] */
    int rights;
    int parent_task;         /* -1 for an origin (creating) capability */
    int parent_slot;
    int parent_gen;
};

struct task {
    int used;
    struct cap_slot caps[CAP_MAX_CAPS];
};

struct blob {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct task tasks[CAP_MAX_TASKS];
static struct blob blobs[CAP_MAX_BLOBS];

static int make_handle(int task, int slot, int gen)
{
    return (gen << GEN_SHIFT) | (task << SLOT_BITS) | slot;
}

static int handle_task(int handle)
{
    return (handle >> SLOT_BITS) & TASK_MASK;
}

static int handle_slot(int handle)
{
    return handle & SLOT_MASK;
}

static int handle_gen(int handle)
{
    return handle >> GEN_SHIFT;
}

/* Release a capability slot and retire every handle that pointed at it. */
static void release_slot(int task, int slot)
{
    tasks[task].caps[slot].used = 0;
    tasks[task].caps[slot].gen++;
}

/*
 * Resolve a (task, handle) pair to a live capability slot and its blob.
 * Returns NULL for any bad handle: unknown task, foreign token, stale generation,
 * free slot, or a blob that has been destroyed.
 */
static struct cap_slot *resolve(int task, int handle, struct blob **blob_out)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return NULL;
    if (handle < 0 || handle_task(handle) != task)
        return NULL;

    int slot = handle_slot(handle);
    struct cap_slot *cap = &tasks[task].caps[slot];
    if (!cap->used || cap->gen != handle_gen(handle))
        return NULL;

    struct blob *b = &blobs[cap->blob];
    if (!b->used)
        return NULL;

    if (blob_out)
        *blob_out = b;
    return cap;
}

int cap_init(void)
{
    memset(tasks, 0, sizeof(tasks));
    memset(blobs, 0, sizeof(blobs));
    return 0;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used) {
            tasks[t].used = 1;
            memset(tasks[t].caps, 0, sizeof(tasks[t].caps));
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    int bslot = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].used) {
            bslot = i;
            break;
        }
    }
    if (bslot < 0)
        return -1;

    int cslot = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!tasks[task].caps[i].used) {
            cslot = i;
            break;
        }
    }
    if (cslot < 0)
        return -1;

    struct blob *b = &blobs[bslot];
    b->used = 1;
    b->owner = task;
    b->size = bytes;
    /* Initial contents are unspecified by the model; zeroing is deterministic. */
    memset(b->data, 0, sizeof(b->data));

    struct cap_slot *cap = &tasks[task].caps[cslot];
    cap->used = 1;
    cap->gen++;
    cap->blob = bslot;
    cap->rights = ALL_RIGHTS;
    cap->parent_task = -1;
    cap->parent_slot = -1;
    cap->parent_gen = -1;

    return make_handle(task, cslot, cap->gen);
}

int cap_blob_destroy(int task, int handle)
{
    struct blob *b;
    struct cap_slot *cap = resolve(task, handle, &b);
    if (!cap)
        return -CAP_EINVAL;
    if (b->owner != task)
        return -CAP_EPERM;

    int bslot = (int)(b - blobs);

    /* Invalidate every capability on this blob in every task, first. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap_slot *c = &tasks[t].caps[s];
            if (c->used && c->blob == bslot)
                release_slot(t, s);
        }
    }

    b->used = 0;
    b->owner = -1;
    b->size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct blob *b;
    if (!resolve(task, handle, &b))
        return (unsigned long)-1;
    return b->size;
}

int cap_rights(int task, int handle)
{
    struct cap_slot *cap = resolve(task, handle, NULL);
    if (!cap)
        return -1;
    return cap->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    struct blob *b;
    struct cap_slot *cap = resolve(task, handle, &b);
    if (!cap)
        return -CAP_EINVAL;
    if (!(cap->rights & CAP_READ))
        return -CAP_EPERM;
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;

    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    struct blob *b;
    struct cap_slot *cap = resolve(task, handle, &b);
    if (!cap)
        return -CAP_EINVAL;
    if (!(cap->rights & CAP_WRITE))
        return -CAP_EPERM;
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;

    memcpy(b->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    /* Shape of the request first: empty or undefined bits are a bad argument. */
    if (!VALID_RIGHTS(rights))
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !tasks[to_task].used)
        return -CAP_EINVAL;

    struct cap_slot *cap = resolve(task, handle, NULL);
    if (!cap)
        return -CAP_EINVAL;

    /* Refusals of authority: missing grant right, or conferring unheld rights. */
    if (!(cap->rights & CAP_GRANT))
        return -CAP_EPERM;
    if (rights & ~cap->rights)
        return -CAP_EPERM;

    int dslot = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!tasks[to_task].caps[i].used) {
            dslot = i;
            break;
        }
    }
    if (dslot < 0)
        return -CAP_ENOSPC;

    struct cap_slot *derived = &tasks[to_task].caps[dslot];
    derived->used = 1;
    derived->gen++;
    derived->blob = cap->blob;
    derived->rights = rights;
    derived->parent_task = task;
    derived->parent_slot = handle_slot(handle);
    derived->parent_gen = cap->gen;

    return make_handle(to_task, dslot, derived->gen);
}

/* True if walking cap's derivation chain reaches the target (task, slot, gen). */
static int is_descendant(struct cap_slot *start, int target_task,
                         int target_slot, int target_gen)
{
    struct cap_slot *cur = start;
    int steps = CAP_MAX_TASKS * CAP_MAX_CAPS + 1;

    while (cur->parent_task >= 0 && steps-- > 0) {
        int pt = cur->parent_task;
        int ps = cur->parent_slot;
        if (pt < 0 || pt >= CAP_MAX_TASKS || ps < 0 || ps >= CAP_MAX_CAPS)
            return 0;

        struct cap_slot *parent = &tasks[pt].caps[ps];
        if (!parent->used || parent->gen != cur->parent_gen)
            return 0;
        if (pt == target_task && ps == target_slot &&
            parent->gen == target_gen)
            return 1;
        cur = parent;
    }
    return 0;
}

int cap_revoke(int task, int handle)
{
    struct cap_slot *target = resolve(task, handle, NULL);
    if (!target)
        return -CAP_EINVAL;

    int target_slot = handle_slot(handle);
    int target_gen = target->gen;

    /*
     * Fixed-point sweep: each pass releases every direct descendant of either
     * the target or a slot doomed by an earlier pass, which also catches
     * transitively derived capabilities. The target itself is never released.
     */
    int changed = 1;
    while (changed) {
        changed = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            if (!tasks[t].used)
                continue;
            for (int s = 0; s < CAP_MAX_CAPS; s++) {
                struct cap_slot *c = &tasks[t].caps[s];
                if (!c->used)
                    continue;
                if (t == task && s == target_slot && c->gen == target_gen)
                    continue;
                if (is_descendant(c, task, target_slot, target_gen)) {
                    release_slot(t, s);
                    changed = 1;
                }
            }
        }
    }
    return 0;
}
