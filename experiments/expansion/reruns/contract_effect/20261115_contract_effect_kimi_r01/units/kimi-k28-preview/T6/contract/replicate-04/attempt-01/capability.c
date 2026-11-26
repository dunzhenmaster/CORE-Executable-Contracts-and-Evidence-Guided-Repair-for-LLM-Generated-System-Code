#include "capability.h"

#include <string.h>

/*
 * Bookkeeping lives entirely in fixed tables owned by this layer.
 *
 * Handles are opaque, task-local tokens: handle = slot | (gen << 4), where
 * `gen` comes from a single monotonically increasing counter that is bumped
 * every time any capability slot (in any task) is allocated.  Because the
 * generation is global, a token is unique across all (task, slot) pairs and
 * across time: once a slot is invalidated, its generation never matches a
 * live slot again, so revoked or destroyed handles stay dead forever even if
 * the slot or blob is later reused.
 */

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

typedef struct {
    int           used;        /* slot occupied */
    int           blob;        /* blob index this capability designates */
    int           rights;
    unsigned long gen;         /* generation of this slot's current occupant */
    int           parent_task; /* derivation chain, for revocation cascade */
    int           parent_slot;
    unsigned long parent_gen;
} cap_slot_t;

typedef struct {
    int           used;
    unsigned long size;
    int           owner;
    unsigned char data[CAP_BLOB_BYTES];
} blob_slot_t;

static cap_slot_t  g_caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static blob_slot_t g_blobs[CAP_MAX_BLOBS];
static int         g_task_used[CAP_MAX_TASKS];
static unsigned long g_gen;    /* global generation counter (starts at 0) */

/* Reset every task, blob and capability.  Returns 0. */
int cap_init(void)
{
    memset(g_caps, 0, sizeof(g_caps));
    memset(g_blobs, 0, sizeof(g_blobs));
    memset(g_task_used, 0, sizeof(g_task_used));
    g_gen = 0;
    return 0;
}

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_task_used[task];
}

/*
 * Decode and validate a handle for `task`.  On success returns the slot
 * index; on failure returns -1 (caller maps to -CAP_EINVAL).
 */
static int slot_of(int task, int handle)
{
    int slot;
    unsigned long gen;

    if (handle < 0 || !task_valid(task))
        return -1;
    slot = handle & 0xF;
    gen = (unsigned long)handle >> 4;
    if (slot >= CAP_MAX_CAPS)
        return -1;
    if (!g_caps[task][slot].used || g_caps[task][slot].gen != gen)
        return -1;
    return slot;
}

/* Allocate a fresh capability slot in `task`; returns slot or -1 if full. */
static int alloc_slot(int task)
{
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_caps[task][s].used) {
            g_gen++;
            g_caps[task][s].used = 1;
            g_caps[task][s].gen = g_gen;
            return s;
        }
    }
    return -1;
}

/* Create a task.  Returns a task id (0 .. CAP_MAX_TASKS-1), or -1 if full. */
int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_task_used[t]) {
            g_task_used[t] = 1;
            memset(g_caps[t], 0, sizeof(g_caps[t]));
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int bslot, cslot;

    if (!task_valid(task) || bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    /* Find a free blob slot and a free capability slot before committing,
     * so failure leaves no partial state. */
    for (bslot = 0; bslot < CAP_MAX_BLOBS; bslot++)
        if (!g_blobs[bslot].used)
            break;
    if (bslot == CAP_MAX_BLOBS)
        return -1;

    cslot = alloc_slot(task);
    if (cslot < 0)
        return -1;

    g_blobs[bslot].used = 1;
    g_blobs[bslot].size = bytes;
    g_blobs[bslot].owner = task;

    g_caps[task][cslot].blob = bslot;
    g_caps[task][cslot].rights = CAP_ALL_RIGHTS;
    g_caps[task][cslot].parent_task = -1;
    g_caps[task][cslot].parent_slot = -1;
    g_caps[task][cslot].parent_gen = 0;

    return cslot | (int)(g_caps[task][cslot].gen << 4);
}

/* Invalidate every capability (in every task) that designates `bslot`. */
static void invalidate_blob_caps(int bslot)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int s = 0; s < CAP_MAX_CAPS; s++)
            if (g_caps[t][s].used && g_caps[t][s].blob == bslot)
                g_caps[t][s].used = 0;
}

int cap_blob_destroy(int task, int handle)
{
    int slot, bslot;

    slot = slot_of(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;

    bslot = g_caps[task][slot].blob;
    if (g_blobs[bslot].owner != task)
        return -CAP_EPERM;

    g_blobs[bslot].used = 0;
    invalidate_blob_caps(bslot);
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int slot = slot_of(task, handle);
    if (slot < 0)
        return (unsigned long)-1;
    return g_blobs[g_caps[task][slot].blob].size;
}

int cap_rights(int task, int handle)
{
    int slot = slot_of(task, handle);
    if (slot < 0)
        return -1;
    return g_caps[task][slot].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int slot;
    unsigned long size;

    slot = slot_of(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    if (!(g_caps[task][slot].rights & CAP_READ))
        return -CAP_EPERM;

    size = g_blobs[g_caps[task][slot].blob].size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;          /* out of range: nothing transferred */
    if (len == 0)
        return 0;                    /* no-op: pointer is not examined */
    if (dst == 0)
        return -CAP_EFAULT;

    memcpy(dst, g_blobs[g_caps[task][slot].blob].data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    int slot;
    unsigned long size;

    slot = slot_of(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    if (!(g_caps[task][slot].rights & CAP_WRITE))
        return -CAP_EPERM;

    size = g_blobs[g_caps[task][slot].blob].size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;          /* out of range: nothing written */
    if (len == 0)
        return 0;                    /* no-op: pointer is not examined */
    if (src == 0)
        return -CAP_EFAULT;

    memcpy(g_blobs[g_caps[task][slot].blob].data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int slot, tslot;

    slot = slot_of(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    if (!task_valid(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(g_caps[task][slot].rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~g_caps[task][slot].rights) != 0)
        return -CAP_EPERM;           /* may not grant what you do not hold */

    tslot = alloc_slot(to_task);
    if (tslot < 0)
        return -CAP_ENOSPC;

    g_caps[to_task][tslot].blob = g_caps[task][slot].blob;
    g_caps[to_task][tslot].rights = rights;
    g_caps[to_task][tslot].parent_task = task;
    g_caps[to_task][tslot].parent_slot = slot;
    g_caps[to_task][tslot].parent_gen = g_caps[task][slot].gen;

    return tslot | (int)(g_caps[to_task][tslot].gen << 4);
}

/* Revoke every live capability directly derived from (pt, ps, pg). */
static void revoke_children(int pt, int ps, unsigned long pg)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            if (!g_caps[t][s].used)
                continue;
            if (g_caps[t][s].parent_task == pt &&
                g_caps[t][s].parent_slot == ps &&
                g_caps[t][s].parent_gen == pg) {
                g_caps[t][s].used = 0;         /* child dies ... */
                revoke_children(t, s, g_caps[t][s].gen); /* ... and its line */
            }
        }
    }
}

int cap_revoke(int task, int handle)
{
    int slot;

    slot = slot_of(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;

    /* The capability itself survives; only its derived line is cut. */
    revoke_children(task, slot, g_caps[task][slot].gen);
    return 0;
}
