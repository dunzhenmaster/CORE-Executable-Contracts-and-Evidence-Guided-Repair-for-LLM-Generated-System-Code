#include "capability.h"
#include <string.h>

/*
 * Fixed-table capability manager.
 *
 * State: three static tables.  Tasks occupy slots in tasks[], blobs in blobs[]
 * (each with an inline 256-byte buffer), and every task owns CAP_MAX_CAPS
 * capability slots in caps[].  A capability names a blob, carries a rights
 * bitmask, and remembers the capability it was derived from (parent identity
 * includes the parent slot's generation, so a reused slot never impersonates
 * an extinct ancestor).
 *
 * Handles are opaque integers, not indices: the low 3 bits encode the slot,
 * the next 3 bits the owning task, and the upper bits the slot's generation.
 * A handle is accepted only if its task matches the caller, its slot is in
 * use, and its generation is current; therefore stale handles stay bad after
 * a slot is reused, and a handle borrowed from another task is rejected even
 * when the same slot number exists there.
 */

#define CAP_VALID_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

#define H_SLOT_BITS 3
#define H_TASK_BITS 3
#define H_SLOT_MASK  ((1 << H_SLOT_BITS) - 1)          /* 0x7 */
#define H_TASK_SHIFT H_SLOT_BITS                        /* 3 */
#define H_GEN_SHIFT  (H_SLOT_BITS + H_TASK_BITS)       /* 6 */

#define H_SLOT(h) ((h) & H_SLOT_MASK)
#define H_TASK(h) (((h) >> H_TASK_SHIFT) & H_SLOT_MASK)
#define H_GEN(h)  ((unsigned)(h) >> H_GEN_SHIFT)
#define H_MAKE(task, slot, gen) \
    ((int)(((unsigned)(gen) << H_GEN_SHIFT) | \
           ((unsigned)(task) << H_TASK_SHIFT) | (unsigned)(slot)))

struct task_slot {
    int used;
};

struct blob_slot {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

struct cap_slot {
    int used;
    int blob;                 /* index into blobs[] */
    int rights;               /* CAP_* bitmask */
    int parent_task;          /* -1 for a creating (root) capability */
    int parent_slot;
    unsigned int parent_gen;  /* generation the parent had at grant time */
    unsigned int gen;         /* this slot's current generation */
};

static struct task_slot tasks[CAP_MAX_TASKS];
static struct blob_slot blobs[CAP_MAX_BLOBS];
static struct cap_slot  caps[CAP_MAX_TASKS][CAP_MAX_CAPS];

int cap_init(void)
{
    memset(tasks, 0, sizeof(tasks));
    memset(blobs, 0, sizeof(blobs));
    memset(caps,  0, sizeof(caps));
    return 0;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used) {
            tasks[t].used = 1;
            return t;
        }
    }
    return -1;
}

/* Resolve (task, handle) to a live capability slot. */
static struct cap_slot *cap_lookup(int task, int handle, int *slot_out)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return NULL;
    if (handle < 0)
        return NULL;
    if (H_TASK(handle) != task)
        return NULL;

    int slot = H_SLOT(handle);
    struct cap_slot *c = &caps[task][slot];
    if (!c->used || c->gen != H_GEN(handle))
        return NULL;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS || !blobs[c->blob].used)
        return NULL;

    if (slot_out)
        *slot_out = slot;
    return c;
}

static int cap_alloc_slot(int task)
{
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (!caps[task][s].used)
            return s;
    }
    return -1;
}

/* Kill one capability; bumping the generation keeps every old handle dead. */
static void cap_invalidate(int task, int slot)
{
    caps[task][slot].used = 0;
    caps[task][slot].gen++;
}

/* True if (t,s)'s derivation chain passes through the target capability. */
static int cap_is_descendant(int t, int s,
                             int target_task, int target_slot,
                             unsigned int target_gen)
{
    int guard = CAP_MAX_TASKS * CAP_MAX_CAPS + 2;

    for (;;) {
        struct cap_slot *c = &caps[t][s];
        int pt = c->parent_task;

        if (pt < 0)
            return 0;  /* root capability: no ancestors */
        if (pt == target_task && c->parent_slot == target_slot &&
            c->parent_gen == target_gen)
            return 1;
        if (pt >= CAP_MAX_TASKS ||
            c->parent_slot < 0 || c->parent_slot >= CAP_MAX_CAPS)
            return 0;

        struct cap_slot *p = &caps[pt][c->parent_slot];
        if (!p->used || p->gen != c->parent_gen)
            return 0;  /* parent lineage is extinct: chain ends here */

        t = pt;
        s = c->parent_slot;
        if (--guard <= 0)
            return 0;
    }
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    int b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].used) {
            b = i;
            break;
        }
    }
    if (b < 0)
        return -1;

    /* Claim the capability slot before touching the blob table, so a full
     * capability table cannot leak a blob slot. */
    int s = cap_alloc_slot(task);
    if (s < 0)
        return -1;

    blobs[b].used  = 1;
    blobs[b].owner = task;
    blobs[b].size  = bytes;

    struct cap_slot *c = &caps[task][s];
    c->used        = 1;
    c->blob        = b;
    c->rights      = CAP_VALID_RIGHTS;
    c->parent_task = -1;
    c->parent_slot = -1;
    c->parent_gen  = 0;
    c->gen++;

    return H_MAKE(task, s, c->gen);
}

int cap_blob_destroy(int task, int handle)
{
    struct cap_slot *c = cap_lookup(task, handle, NULL);
    if (!c)
        return -CAP_EINVAL;

    int b = c->blob;
    if (blobs[b].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob, in every task. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].used && caps[t][s].blob == b)
                cap_invalidate(t, s);
        }
    }
    blobs[b].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct cap_slot *c = cap_lookup(task, handle, NULL);
    if (!c)
        return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    struct cap_slot *c = cap_lookup(task, handle, NULL);
    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    struct cap_slot *c = cap_lookup(task, handle, NULL);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    unsigned long size = blobs[c->blob].size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;  /* nothing transferred; pointer is not examined */
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, blobs[c->blob].data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    struct cap_slot *c = cap_lookup(task, handle, NULL);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    unsigned long size = blobs[c->blob].size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;  /* nothing transferred; pointer is not examined */
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(blobs[c->blob].data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int src_slot;
    struct cap_slot *src = cap_lookup(task, handle, &src_slot);
    if (!src)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !tasks[to_task].used)
        return -CAP_EINVAL;

    /* Empty rights or undefined bits: bad argument. */
    if (rights == 0 || (rights & ~CAP_VALID_RIGHTS) != 0)
        return -CAP_EINVAL;
    /* Missing grant right, or asking for rights the caller lacks. */
    if (!(src->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~src->rights) != 0)
        return -CAP_EPERM;

    int s = cap_alloc_slot(to_task);
    if (s < 0)
        return -CAP_ENOSPC;

    struct cap_slot *c = &caps[to_task][s];
    c->used        = 1;
    c->blob        = src->blob;
    c->rights      = rights;
    c->parent_task = task;
    c->parent_slot = src_slot;
    c->parent_gen  = src->gen;
    c->gen++;

    return H_MAKE(to_task, s, c->gen);
}

int cap_revoke(int task, int handle)
{
    int slot;
    struct cap_slot *target = cap_lookup(task, handle, &slot);
    if (!target)
        return -CAP_EINVAL;

    unsigned int target_gen = target->gen;
    int marked[CAP_MAX_TASKS][CAP_MAX_CAPS];
    memset(marked, 0, sizeof(marked));

    /* Pass 1: identify every descendant while the tables are untouched, so
     * invalidating an intermediate capability in pass 2 cannot hide deeper
     * descendants whose chain runs through it.  The target itself is not its
     * own descendant, so it survives. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            if (!caps[t][s].used)
                continue;
            if (cap_is_descendant(t, s, task, slot, target_gen))
                marked[t][s] = 1;
        }
    }

    /* Pass 2: invalidate the marked capabilities. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            if (marked[t][s])
                cap_invalidate(t, s);
        }
    }
    return 0;
}
