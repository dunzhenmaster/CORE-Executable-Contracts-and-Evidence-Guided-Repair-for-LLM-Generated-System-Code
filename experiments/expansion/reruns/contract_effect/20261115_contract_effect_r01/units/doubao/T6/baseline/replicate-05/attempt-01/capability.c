#include "capability.h"

#include <string.h>

/*
 * Capability-based object manager.
 *
 * All state lives in the two fixed tables below. No heap allocation, threads,
 * signals, atomics or filesystem access are used.
 *
 * Handles are opaque tokens, not slot indices: a handle packs the owning task,
 * the capability slot and the slot generation, then scrambles the bits with a
 * fixed key. A handle is only valid for the task encoded in it, and once a slot
 * is freed its generation advances so every previously issued handle for that
 * slot stays invalid even if the slot is reused.
 */

#define CAP_ALL_RIGHTS       (CAP_READ | CAP_WRITE | CAP_GRANT)
#define CAP_VALID_RIGHTS     CAP_ALL_RIGHTS

#define HANDLE_KEY           0x37F2A91Cu
#define SLOT_BITS            3
#define TASK_BITS            3
#define SLOT_MASK            ((1u << SLOT_BITS) - 1u)   /* 7 */
#define TASK_MASK            ((1u << TASK_BITS) - 1u)   /* 7 */
#define GEN_BITS             21
#define GEN_MASK             ((1u << GEN_BITS) - 1u)

typedef struct {
    int           used;
    int           blob;         /* index into blobs[] */
    int           rights;       /* CAP_* bitmask */
    int           parent_task;  /* -1 for a creator capability */
    int           parent_slot;
    unsigned int  parent_gen;   /* generation of the parent slot at grant time */
    unsigned int  blob_gen;     /* blob generation recorded at install time */
    unsigned int  gen;          /* generation of this capability slot */
} Cap;

typedef struct {
    int  used;
    Cap  caps[CAP_MAX_CAPS];
} Task;

typedef struct {
    int            used;
    int            owner;
    unsigned long  size;
    unsigned int   gen;
    unsigned char  data[CAP_BLOB_BYTES];
} Blob;

static Task tasks[CAP_MAX_TASKS];
static Blob blobs[CAP_MAX_BLOBS];

/* ---- handle packing ---------------------------------------------------- */

static int pack_handle(int task, int slot, unsigned int gen)
{
    unsigned int raw = ((gen & GEN_MASK) << (SLOT_BITS + TASK_BITS))
                     | ((unsigned int)(task & TASK_MASK) << SLOT_BITS)
                     | (unsigned int)(slot & SLOT_MASK);
    return (int)((raw ^ HANDLE_KEY) & 0x7FFFFFFFu);
}

/* Resolve a handle for the given task. Returns the capability, or NULL. */
static Cap *resolve_cap(int task, int handle, int *slot_out)
{
    unsigned int  raw;
    int           slot, htask;
    unsigned int  gen;
    Cap          *c;
    Blob         *b;

    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return NULL;
    if (handle < 0)
        return NULL;

    raw   = (unsigned int)handle ^ HANDLE_KEY;
    slot  = (int)(raw & SLOT_MASK);
    htask = (int)((raw >> SLOT_BITS) & TASK_MASK);
    gen   = (raw >> (SLOT_BITS + TASK_BITS)) & GEN_MASK;

    /* A handle is bound to the task it was issued to. */
    if (htask != task)
        return NULL;

    c = &tasks[task].caps[slot];
    if (!c->used || c->gen != gen)
        return NULL;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS)
        return NULL;

    b = &blobs[c->blob];
    if (!b->used || b->gen != c->blob_gen)
        return NULL;

    if (slot_out)
        *slot_out = slot;
    return c;
}

/* Allocate a capability slot in an existing task. Returns slot or -1. */
static int alloc_cap_slot(int task)
{
    int s;

    for (s = 0; s < CAP_MAX_CAPS; s++) {
        Cap *c = &tasks[task].caps[s];
        if (!c->used) {
            c->used = 1;
            c->gen++;          /* retire any handle previously issued here */
            return s;
        }
    }
    return -1;
}

/* True if c's derivation chain reaches (root_task, root_slot). */
static int is_descendant(const Cap *c, int root_task, int root_slot)
{
    int           pt  = c->parent_task;
    int           ps  = c->parent_slot;
    unsigned int  pg  = c->parent_gen;
    int           hops = 0;
    const int     max_hops = CAP_MAX_TASKS * CAP_MAX_CAPS;

    while (pt >= 0) {
        const Cap *p;

        if (hops++ > max_hops)
            return 0;
        if (pt >= CAP_MAX_TASKS || !tasks[pt].used)
            return 0;
        if (ps < 0 || ps >= CAP_MAX_CAPS)
            return 0;

        p = &tasks[pt].caps[ps];
        if (!p->used || p->gen != pg)
            return 0;                 /* ancestor no longer exists: chain ends */
        if (pt == root_task && ps == root_slot)
            return 1;

        pt = p->parent_task;
        ps = p->parent_slot;
        pg = p->parent_gen;
    }
    return 0;
}

/* ---- public API -------------------------------------------------------- */

int cap_init(void)
{
    memset(tasks, 0, sizeof(tasks));
    memset(blobs, 0, sizeof(blobs));
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used) {
            memset(&tasks[t], 0, sizeof(tasks[t]));
            tasks[t].used = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int   bi = -1, slot, i;
    Blob *b;
    Cap  *c;

    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].used) {
            bi = i;
            break;
        }
    }
    if (bi < 0)
        return -1;

    slot = alloc_cap_slot(task);
    if (slot < 0)
        return -1;

    b = &blobs[bi];
    b->used  = 1;
    b->owner = task;
    b->size  = bytes;
    b->gen++;                      /* a reused slot starts a new generation */

    c = &tasks[task].caps[slot];
    c->blob        = bi;
    c->rights      = CAP_ALL_RIGHTS;
    c->parent_task = -1;
    c->parent_slot = -1;
    c->parent_gen  = 0;
    c->blob_gen    = b->gen;

    return pack_handle(task, slot, c->gen);
}

int cap_blob_destroy(int task, int handle)
{
    Cap          *c;
    Blob         *b;
    int           bi, t, s;
    unsigned int  bgen;

    c = resolve_cap(task, handle, NULL);
    if (!c)
        return -CAP_EINVAL;

    b = &blobs[c->blob];
    if (b->owner != task)
        return -CAP_EPERM;

    bi   = c->blob;
    bgen = b->gen;

    /* Invalidate every capability on this blob in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            Cap *p = &tasks[t].caps[s];
            if (p->used && p->blob == bi && p->blob_gen == bgen) {
                p->used = 0;
                p->gen++;
            }
        }
    }

    b->used  = 0;
    b->owner = -1;
    b->size  = 0;
    b->gen++;

    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    Cap *c = resolve_cap(task, handle, NULL);

    if (!c)
        return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    Cap *c = resolve_cap(task, handle, NULL);

    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    Cap  *c;
    Blob *b;

    c = resolve_cap(task, handle, NULL);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;                  /* do not examine dst */
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    Cap  *c;
    Blob *b;

    c = resolve_cap(task, handle, NULL);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;                  /* do not examine src */
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(b->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    Cap *c, *n;
    int  caller_slot, slot;

    /* Empty requests and undefined bits are bad arguments. */
    if (rights == 0 || (rights & ~CAP_VALID_RIGHTS) != 0)
        return -CAP_EINVAL;

    c = resolve_cap(task, handle, &caller_slot);
    if (!c)
        return -CAP_EINVAL;

    /* Missing CAP_GRANT and over-broad requests are refusals of authority. */
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !tasks[to_task].used)
        return -CAP_EINVAL;

    slot = alloc_cap_slot(to_task);
    if (slot < 0)
        return -CAP_ENOSPC;

    n = &tasks[to_task].caps[slot];
    n->blob        = c->blob;
    n->rights      = rights;
    n->parent_task = task;
    n->parent_slot = caller_slot;
    n->parent_gen  = c->gen;
    n->blob_gen    = blobs[c->blob].gen;

    return pack_handle(to_task, slot, n->gen);
}

int cap_revoke(int task, int handle)
{
    int            root_slot, t, s;
    Cap           *root;
    unsigned char  kill[CAP_MAX_TASKS][CAP_MAX_CAPS];

    root = resolve_cap(task, handle, &root_slot);
    if (!root)
        return -CAP_EINVAL;

    /*
     * Mark first and free afterwards: freeing descendants while scanning would
     * break the parent chains of transitive descendants still to be checked.
     */
    memset(kill, 0, sizeof(kill));

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            Cap *c = &tasks[t].caps[s];

            if (t == task && s == root_slot)
                continue;          /* the given capability itself survives */
            if (c->used && is_descendant(c, task, root_slot))
                kill[t][s] = 1;
        }
    }

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (kill[t][s]) {
                tasks[t].caps[s].used = 0;
                tasks[t].caps[s].gen++;
            }
        }
    }

    return 0;
}
