/*
 * capability.c - capability-based object manager (microkernel style).
 *
 * All bookkeeping lives in fixed static tables; no allocator, no threads,
 * no signals, no filesystem access.
 *
 * Handles are opaque tokens (a monotonically increasing 64-bit counter, handed
 * out one per capability ever installed). A handle resolves only if some *live*
 * capability entry carries exactly that token *and* belongs to the task the call
 * names. Because tokens are never reused, an invalidated or revoked handle can
 * never be made live again, and because the task id is part of the match, a
 * handle from one task is a bad handle for another even if the two tasks occupy
 * the same slot index in their tables.
 */

#include "capability.h"

#define N_CAPS (CAP_MAX_TASKS * CAP_MAX_CAPS)

typedef struct {
    int           in_use;
    int           task;    /* task whose table owns this slot */
    int           blob;    /* blob index, or -1 */
    int           rights;
    int           parent;  /* index of the capability this was derived from, or -1 */
    unsigned long token;   /* the handle value handed out for this capability */
} cap_entry;

typedef struct {
    int           in_use;
    int           owner;
    unsigned long size;
} blob_entry;

static cap_entry  caps[N_CAPS];
static blob_entry blobs[CAP_MAX_BLOBS];
static unsigned char blob_data[CAP_MAX_BLOBS][CAP_BLOB_BYTES];
static int        task_live[CAP_MAX_TASKS];
static unsigned long next_token;

/* ------------------------------------------------------------------ helpers */

static int task_valid(int t)
{
    return t >= 0 && t < CAP_MAX_TASKS && task_live[t];
}

/* Resolve (task, handle) to a live capability entry, or -1. */
static int find_cap(int task, int handle)
{
    if (handle < 0)
        return -1;
    {
        unsigned long tok = (unsigned long)handle;
        int i;
        for (i = 0; i < N_CAPS; i++) {
            if (caps[i].in_use && caps[i].task == task && caps[i].token == tok)
                return i;
        }
    }
    return -1;
}

/* First free slot in a task's table, or -1. */
static int free_slot(int task)
{
    int s;
    for (s = 0; s < CAP_MAX_CAPS; s++) {
        int i = task * CAP_MAX_CAPS + s;
        if (!caps[i].in_use)
            return i;
    }
    return -1;
}

static unsigned long blob_size_of(int entry)
{
    int b = caps[entry].blob;
    if (b < 0 || !blobs[b].in_use)
        return (unsigned long)-1;
    return blobs[b].size;
}

/* -------------------------------------------------------------------- init */

int cap_init(void)
{
    int i;
    for (i = 0; i < N_CAPS; i++) {
        caps[i].in_use = 0;
        caps[i].task   = -1;
        caps[i].blob   = -1;
        caps[i].rights = 0;
        caps[i].parent = -1;
        caps[i].token  = 0;
    }
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        blobs[i].in_use = 0;
        blobs[i].owner  = -1;
        blobs[i].size   = 0;
    }
    for (i = 0; i < CAP_MAX_TASKS; i++)
        task_live[i] = 0;

    next_token = 1;
    return 0;
}

int cap_task_create(void)
{
    int i;
    for (i = 0; i < CAP_MAX_TASKS; i++) {
        if (!task_live[i]) {
            task_live[i] = 1;
            return i;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------- blobs */

int cap_blob_create(int task, unsigned long bytes)
{
    int b, slot;

    if (!task_valid(task))
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++)
        if (!blobs[b].in_use)
            break;
    if (b == CAP_MAX_BLOBS)
        return -1;

    slot = free_slot(task);
    if (slot < 0)
        return -1;

    blobs[b].in_use = 1;
    blobs[b].owner  = task;
    blobs[b].size   = bytes;

    caps[slot].in_use = 1;
    caps[slot].task   = task;
    caps[slot].blob   = b;
    caps[slot].rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    caps[slot].parent = -1;                 /* a root capability */
    caps[slot].token  = next_token++;

    return (int)caps[slot].token;
}

int cap_blob_destroy(int task, int handle)
{
    int e = find_cap(task, handle);
    int b, i;

    if (e < 0)
        return -CAP_EINVAL;

    b = caps[e].blob;
    if (b < 0 || !blobs[b].in_use)
        return -CAP_EINVAL;

    if (blobs[b].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob, in every task. */
    for (i = 0; i < N_CAPS; i++)
        if (caps[i].in_use && caps[i].blob == b)
            caps[i].in_use = 0;

    blobs[b].in_use = 0;
    blobs[b].owner  = -1;
    blobs[b].size   = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int e = find_cap(task, handle);
    if (e < 0)
        return (unsigned long)-1;
    return blob_size_of(e);
}

int cap_rights(int task, int handle)
{
    int e = find_cap(task, handle);
    if (e < 0)
        return -1;
    return caps[e].rights;
}

/* ------------------------------------------------------------------ access */

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    int e = find_cap(task, handle);
    int b;
    unsigned long size, k;

    if (e < 0)
        return -CAP_EINVAL;
    if (!(caps[e].rights & CAP_READ))
        return -CAP_EPERM;

    b = caps[e].blob;
    if (b < 0 || !blobs[b].in_use)
        return -CAP_EINVAL;
    size = blobs[b].size;

    if (off > size)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;                       /* transfers nothing; pointer not examined */
    if (len > size - off)               /* no overflow: size - off >= 0 */
        return -CAP_EFAULT;
    if (dst == NULL)
        return -CAP_EFAULT;

    for (k = 0; k < len; k++)
        ((unsigned char *)dst)[k] = blob_data[b][off + k];
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    int e = find_cap(task, handle);
    int b;
    unsigned long size, k;

    if (e < 0)
        return -CAP_EINVAL;
    if (!(caps[e].rights & CAP_WRITE))
        return -CAP_EPERM;

    b = caps[e].blob;
    if (b < 0 || !blobs[b].in_use)
        return -CAP_EINVAL;
    size = blobs[b].size;

    if (off > size)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;                       /* transfers nothing; pointer not examined */
    if (len > size - off)
        return -CAP_EFAULT;
    if (src == NULL)
        return -CAP_EFAULT;

    for (k = 0; k < len; k++)
        blob_data[b][off + k] = ((const unsigned char *)src)[k];
    return (long)len;
}

/* ------------------------------------------------------- grant / revoke */

int cap_grant(int task, int handle, int to_task, int rights)
{
    int e = find_cap(task, handle);
    int slot;

    if (e < 0)
        return -CAP_EINVAL;
    if (!task_valid(to_task))
        return -CAP_EINVAL;

    /* A request that is empty or names undefined bits is a bad argument. */
    if (rights == 0)
        return -CAP_EINVAL;
    if (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT))
        return -CAP_EINVAL;

    /* Missing CAP_GRANT, or a request for authority the caller does not hold. */
    if (!(caps[e].rights & CAP_GRANT))
        return -CAP_EPERM;
    if (rights & ~caps[e].rights)
        return -CAP_EPERM;

    slot = free_slot(to_task);
    if (slot < 0)
        return -CAP_ENOSPC;

    caps[slot].in_use = 1;
    caps[slot].task   = to_task;
    caps[slot].blob   = caps[e].blob;
    caps[slot].rights = rights;
    caps[slot].parent = e;                  /* derived from the caller's cap */
    caps[slot].token  = next_token++;

    return (int)caps[slot].token;
}

int cap_revoke(int task, int handle)
{
    int root = find_cap(task, handle);
    int i;

    if (root < 0)
        return -CAP_EINVAL;

    /*
     * Kill every capability whose derivation chain reaches `root`. Parents are
     * left intact while we sweep, so a descendant reached later can still walk
     * up through an already-killed intermediate to find `root`; no slot is
     * reused during the sweep, so the chain is stable. `root` itself survives.
     */
    for (i = 0; i < N_CAPS; i++) {
        int p;
        if (i == root || !caps[i].in_use)
            continue;
        p = caps[i].parent;
        while (p != -1) {
            if (p == root) {
                caps[i].in_use = 0;
                break;
            }
            p = caps[p].parent;
        }
    }
    return 0;
}
