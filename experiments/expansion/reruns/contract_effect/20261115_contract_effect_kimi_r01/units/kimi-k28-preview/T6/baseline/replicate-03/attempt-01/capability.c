#include "capability.h"

/*
 * Fixed-table implementation of the capability-based object manager.
 * All bookkeeping lives in statics owned by this layer; no allocator,
 * no threads, no signals.
 *
 * Handle encoding (opaque token, never a raw index):
 *   bits 0..2  capability slot in the owning task's table
 *   bits 3..5  task id the handle belongs to
 *   bits 6..13 per-slot generation (bumped whenever the slot is freed, so
 *            stale handle values can never name a reused slot)
 * A handle presented with a different task id, a stale generation, or a
 * freed/revoked slot is simply a bad handle (-CAP_EINVAL).
 */

#define CAP_VALID_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

typedef struct {
    int      in_use;
    int      blob;        /* index into blobs[] */
    unsigned blob_gen;    /* generation the cap was taken at; mismatch => dead */
    int      rights;
    int      parent_task; /* derivation chain, -1 for the owner's root cap */
    int      parent_slot;
    unsigned gen;         /* slot generation, for handle tokens */
} cap_slot_t;

typedef struct {
    int       in_use;
    int       owner;
    unsigned  size;
    unsigned  gen;        /* bumped on destroy so old caps go stale */
} blob_slot_t;

static int         task_in_use[CAP_MAX_TASKS];
static cap_slot_t  caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static blob_slot_t blobs[CAP_MAX_BLOBS];
static unsigned char blob_data[CAP_MAX_BLOBS][CAP_BLOB_BYTES];

/* Build a handle token for (task, slot) from the slot's current state. */
static int make_handle(int task, int slot)
{
    return (int)(slot | (task << 3) | (caps[task][slot].gen << 6));
}

/* Decode and fully validate a handle for the given task id.
 * Returns 0 and sets *slot on success, -CAP_EINVAL otherwise. */
static int resolve(int task, int handle, int *slot)
{
    int s, t;
    unsigned g;

    if (task < 0 || task >= CAP_MAX_TASKS)
        return -CAP_EINVAL;
    if (handle < 0)
        return -CAP_EINVAL;
    s = handle & 0x7;
    t = (handle >> 3) & 0x7;
    g = (unsigned)(handle >> 6) & 0xffu;
    if (t != task)
        return -CAP_EINVAL;            /* another task's handle */
    if (s < 0 || s >= CAP_MAX_CAPS)
        return -CAP_EINVAL;
    if (!caps[t][s].in_use)
        return -CAP_EINVAL;
    if (caps[t][s].gen != g)
        return -CAP_EINVAL;            /* stale token for a reused slot */
    if (!blobs[caps[t][s].blob].in_use ||
        blobs[caps[t][s].blob].gen != caps[t][s].blob_gen)
        return -CAP_EINVAL;            /* blob destroyed */
    *slot = s;
    return 0;
}

/* Free a slot, bumping its generation so old handle values stay unusable. */
static void free_slot(int task, int slot)
{
    caps[task][slot].in_use = 0;
    caps[task][slot].blob = -1;
    caps[task][slot].parent_task = -1;
    caps[task][slot].parent_slot = -1;
    caps[task][slot].gen++;
}

int cap_init(void)
{
    int t, s, b;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        task_in_use[t] = 0;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            caps[t][s].in_use = 0;
            caps[t][s].blob = -1;
            caps[t][s].blob_gen = 0;
            caps[t][s].rights = 0;
            caps[t][s].parent_task = -1;
            caps[t][s].parent_slot = -1;
            caps[t][s].gen = 1;
        }
    }
    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        blobs[b].in_use = 0;
        blobs[b].owner = -1;
        blobs[b].size = 0;
        blobs[b].gen = 1;
    }
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++)
        if (!task_in_use[t]) {
            task_in_use[t] = 1;
            return t;
        }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b, s;

    if (task < 0 || task >= CAP_MAX_TASKS)
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++)
        if (!blobs[b].in_use)
            break;
    if (b >= CAP_MAX_BLOBS)
        return -1;

    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (!caps[task][s].in_use)
            break;
    if (s >= CAP_MAX_CAPS)
        return -1;

    blobs[b].in_use = 1;
    blobs[b].owner = task;
    blobs[b].size = (unsigned)bytes;
    blobs[b].gen++;                 /* stale caps from a previous tenant die */

    caps[task][s].in_use = 1;
    caps[task][s].blob = b;
    caps[task][s].blob_gen = blobs[b].gen;
    caps[task][s].rights = CAP_VALID_RIGHTS;
    caps[task][s].parent_task = -1; /* root capability */
    caps[task][s].parent_slot = -1;
    caps[task][s].gen++;            /* fresh token for this slot */

    return make_handle(task, s);
}

int cap_blob_destroy(int task, int handle)
{
    int s, b, t, i;

    if (resolve(task, handle, &s) != 0)
        return -CAP_EINVAL;
    b = caps[task][s].blob;
    if (blobs[b].owner != task)
        return -CAP_EPERM;

    /* invalidate every capability on this blob in every task */
    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (i = 0; i < CAP_MAX_CAPS; i++)
            if (caps[t][i].in_use && caps[t][i].blob == b)
                free_slot(t, i);

    blobs[b].in_use = 0;
    blobs[b].owner = -1;
    blobs[b].size = 0;
    blobs[b].gen++;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int s;

    if (resolve(task, handle, &s) != 0)
        return (unsigned long)-1;
    return (unsigned long)blobs[caps[task][s].blob].size;
}

int cap_rights(int task, int handle)
{
    int s;

    if (resolve(task, handle, &s) != 0)
        return -1;
    return caps[task][s].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int s, b;
    unsigned size;

    if (resolve(task, handle, &s) != 0)
        return -CAP_EINVAL;
    if (!(caps[task][s].rights & CAP_READ))
        return -CAP_EPERM;
    b = caps[task][s].blob;
    size = blobs[b].size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == 0)
        return -CAP_EFAULT;
    {
        unsigned char *d = (unsigned char *)dst;
        unsigned long i;
        for (i = 0; i < len; i++)
            d[i] = blob_data[b][off + i];
    }
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    int s, b;
    unsigned size;

    if (resolve(task, handle, &s) != 0)
        return -CAP_EINVAL;
    if (!(caps[task][s].rights & CAP_WRITE))
        return -CAP_EPERM;
    b = caps[task][s].blob;
    size = blobs[b].size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == 0)
        return -CAP_EFAULT;
    {
        const unsigned char *p = (const unsigned char *)src;
        unsigned long i;
        for (i = 0; i < len; i++)
            blob_data[b][off + i] = p[i];
    }
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int s, d;

    if (resolve(task, handle, &s) != 0)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS)
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_VALID_RIGHTS) != 0)
        return -CAP_EINVAL;          /* empty or names undefined bits */
    if (!(caps[task][s].rights & CAP_GRANT))
        return -CAP_EPERM;           /* refusal of authority */
    if ((rights & ~caps[task][s].rights) != 0)
        return -CAP_EPERM;           /* may not confer unheld rights */

    for (d = 0; d < CAP_MAX_CAPS; d++)
        if (!caps[to_task][d].in_use)
            break;
    if (d >= CAP_MAX_CAPS)
        return -CAP_ENOSPC;

    caps[to_task][d].in_use = 1;
    caps[to_task][d].blob = caps[task][s].blob;
    caps[to_task][d].blob_gen = caps[task][s].blob_gen;
    caps[to_task][d].rights = rights;
    caps[to_task][d].parent_task = task;
    caps[to_task][d].parent_slot = s;
    caps[to_task][d].gen++;

    return make_handle(to_task, d);
}

/* Is (pt, ps) an ancestor of (task, slot), caps on the same live blob? */
static int is_descendant_of(int task, int slot, int pt, int ps)
{
    int t = task, s = slot, hops = 0;

    while (hops < CAP_MAX_TASKS * CAP_MAX_CAPS) {
        if (t == pt && s == ps)
            return 1;
        if (!caps[t][s].in_use)
            return 0;
        t = caps[t][s].parent_task;
        s = caps[t][s].parent_slot;
        if (t < 0 || s < 0)
            return 0;
        hops++;
    }
    return 0;
}

int cap_revoke(int task, int handle)
{
    int s, t, i;

    if (resolve(task, handle, &s) != 0)
        return -CAP_EINVAL;

    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (i = 0; i < CAP_MAX_CAPS; i++)
            if (caps[t][i].in_use &&
                is_descendant_of(t, i, task, s))
                free_slot(t, i);
    return 0;
}
