#include <string.h>

#include "capability.h"

/*
 * Fixed-table capability manager.
 *
 * Handle encoding (all in one non-negative int):
 *   bits 0..2  : capability slot index in the task's cap table (0..7)
 *   bits 3..5  : owning task id (0..5) -- makes a handle task-specific
 *   bits 6..   : per-slot generation, bumped every time the slot is
 *                invalidated, so stale handles never match a reused slot.
 *
 * Every capability remembers its parent (the capability it was derived
 * from); root capabilities (installed by cap_blob_create) have no parent.
 * Capabilities reference blobs by (slot, generation) as well, so a blob
 * slot reused after destroy can never be confused with the old blob.
 */

#define CAP_SLOT_BITS 3
#define CAP_TASK_BITS 3
#define CAP_SLOT_MASK ((1 << CAP_SLOT_BITS) - 1)
#define CAP_TASK_SHIFT CAP_SLOT_BITS
#define CAP_GEN_SHIFT (CAP_SLOT_BITS + CAP_TASK_BITS)
#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

struct cap {
    int used;
    int token;          /* exact handle value this slot is known by   */
    int gen;            /* generation embedded in token               */
    int blob_idx;       /* blob slot                                  */
    int blob_gen;       /* blob generation at install time            */
    int rights;         /* CAP_* bitmask                              */
    int parent_task;    /* -1 for a root (creator) capability         */
    int parent_slot;
};

struct task {
    int used;
    struct cap caps[CAP_MAX_CAPS];
};

struct blob {
    int used;
    int gen;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct task tasks[CAP_MAX_TASKS];
static struct blob blobs[CAP_MAX_BLOBS];

static int make_token(int task, int slot, int gen)
{
    return (gen << CAP_GEN_SHIFT) | (task << CAP_TASK_SHIFT) | slot;
}

/* Validate a handle for `task`. Returns the slot and live cap, or NULL. */
static struct cap *cap_resolve(int task, int handle, int *slot_out,
                               struct blob **blob_out)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return NULL;
    if (handle < 0)
        return NULL;

    int slot = handle & CAP_SLOT_MASK;
    int handle_task = (handle >> CAP_TASK_SHIFT) &
                      ((1 << CAP_TASK_BITS) - 1);
    if (handle_task != task || slot >= CAP_MAX_CAPS)
        return NULL;

    struct cap *c = &tasks[task].caps[slot];
    if (!c->used || c->token != handle)
        return NULL;

    struct blob *b = &blobs[c->blob_idx];
    if (!b->used || b->gen != c->blob_gen)
        return NULL;

    if (slot_out)
        *slot_out = slot;
    if (blob_out)
        *blob_out = b;
    return c;
}

static void cap_invalidate(int task, int slot)
{
    struct cap *c = &tasks[task].caps[slot];
    c->used = 0;
    c->gen++;               /* old token can never match again */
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

    int bi = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].used) {
            bi = i;
            break;
        }
    }
    if (bi < 0)
        return -1;

    int cs = -1;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (!tasks[task].caps[s].used) {
            cs = s;
            break;
        }
    }
    if (cs < 0)
        return -1;

    struct blob *b = &blobs[bi];
    b->used = 1;
    b->gen++;               /* distinguish from any prior occupant */
    b->owner = task;
    b->size = bytes;
    /* initial contents are unspecified by the spec */

    struct cap *c = &tasks[task].caps[cs];
    c->used = 1;
    c->blob_idx = bi;
    c->blob_gen = b->gen;
    c->rights = CAP_ALL_RIGHTS;
    c->parent_task = -1;
    c->parent_slot = -1;
    c->token = make_token(task, cs, c->gen);
    return c->token;
}

int cap_blob_destroy(int task, int handle)
{
    int slot;
    struct cap *c = cap_resolve(task, handle, &slot, NULL);
    if (!c)
        return -CAP_EINVAL;

    int bi = c->blob_idx;
    struct blob *b = &blobs[bi];
    if (b->owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob, in every task. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap *x = &tasks[t].caps[s];
            if (x->used && x->blob_idx == bi)
                cap_invalidate(t, s);
        }
    }

    b->used = 0;
    b->gen++;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct blob *b;
    struct cap *c = cap_resolve(task, handle, NULL, &b);
    if (!c)
        return (unsigned long)-1;
    return b->size;
}

int cap_rights(int task, int handle)
{
    struct cap *c = cap_resolve(task, handle, NULL, NULL);
    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    struct blob *b;
    struct cap *c = cap_resolve(task, handle, NULL, &b);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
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
    struct cap *c = cap_resolve(task, handle, NULL, &b);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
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
    struct cap *c = cap_resolve(task, handle, NULL, NULL);
    if (!c)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !tasks[to_task].used)
        return -CAP_EINVAL;
    /* Empty rights or undefined bits are bad arguments, not authority. */
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    int cs = -1;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (!tasks[to_task].caps[s].used) {
            cs = s;
            break;
        }
    }
    if (cs < 0)
        return -CAP_ENOSPC;

    struct cap *child = &tasks[to_task].caps[cs];
    child->used = 1;
    child->blob_idx = c->blob_idx;
    child->blob_gen = c->blob_gen;
    child->rights = rights;
    child->parent_task = task;
    child->parent_slot = handle & CAP_SLOT_MASK;
    child->token = make_token(to_task, cs, child->gen);
    return child->token;
}

int cap_revoke(int task, int handle)
{
    int root_slot;
    struct cap *root = cap_resolve(task, handle, &root_slot, NULL);
    if (!root)
        return -CAP_EINVAL;

    /*
     * Mark the transitive derivation closure under the root (the root
     * itself is never marked). Fixed-point sweep: a cap is descendant if
     * its parent is the root or itself a marked descendant.
     */
    int marked[CAP_MAX_TASKS][CAP_MAX_CAPS];
    memset(marked, 0, sizeof(marked));

    int changed = 1;
    while (changed) {
        changed = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            if (!tasks[t].used)
                continue;
            for (int s = 0; s < CAP_MAX_CAPS; s++) {
                struct cap *x = &tasks[t].caps[s];
                if (!x->used || marked[t][s])
                    continue;
                if (x->parent_task < 0)
                    continue;
                int pt = x->parent_task;
                int ps = x->parent_slot;
                int is_child_of_root = (pt == task && ps == root_slot);
                int is_child_of_marked =
                    tasks[pt].used && marked[pt][ps];
                if (is_child_of_root || is_child_of_marked) {
                    marked[t][s] = 1;
                    changed = 1;
                }
            }
        }
    }

    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            if (marked[t][s])
                cap_invalidate(t, s);
        }
    }
    return 0;
}
