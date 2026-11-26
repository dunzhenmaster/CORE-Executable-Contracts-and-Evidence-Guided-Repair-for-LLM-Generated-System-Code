#include "capability.h"

/*
 * All bookkeeping lives in fixed tables owned by this layer: no system
 * allocator, no threads, no signals.
 *
 * Handles are opaque tokens: handle = (generation << SLOT_BITS) | slot.
 * Each (task, slot) pair carries a generation counter that is bumped on
 * every install and on every invalidation, so stale handles (after revoke
 * or blob destruction, even across slot reuse) simply fail to resolve.
 */

#define CAP_SLOT_BITS 3 /* CAP_MAX_CAPS == 8 */
#define CAP_SLOT_MASK ((1u << CAP_SLOT_BITS) - 1u)
#define CAP_VALID(rights_) ((rights_) != 0)

typedef struct {
    int used;
    int blob;   /* index into blobs[], -1 if none */
    int rights; /* CAP_READ | CAP_WRITE | CAP_GRANT bits */
    int ptask;  /* parent capability: task index, -1 for a root */
    int pslot;  /* parent capability: slot index, -1 for a root */
} cap_slot_t;

typedef struct {
    int used;
    int owner;
    unsigned long size;
} blob_slot_t;

static blob_slot_t blobs[CAP_MAX_BLOBS];
static cap_slot_t caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static unsigned long gens[CAP_MAX_TASKS][CAP_MAX_CAPS];
static unsigned char blob_bytes[CAP_MAX_BLOBS][CAP_BLOB_BYTES];
static int task_used[CAP_MAX_TASKS];

static int handle_gen(int handle)
{
    return handle >> CAP_SLOT_BITS;
}

static int handle_slot(int handle)
{
    return handle & (int)CAP_SLOT_MASK;
}

static int make_handle(int task, int slot)
{
    return (int)((gens[task][slot] << CAP_SLOT_BITS) | (unsigned long)slot);
}

/* Resolve a handle for a task to a live slot, or -1. */
static int resolve(int task, int handle)
{
    int slot;
    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task])
        return -1;
    if (handle < 0 || handle_gen(handle) != (int)gens[task][handle_slot(handle)])
        return -1;
    slot = handle_slot(handle);
    if (!caps[task][slot].used)
        return -1;
    return slot;
}

int cap_init(void)
{
    int t, s, b;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        task_used[t] = 0;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            caps[t][s].used = 0;
            caps[t][s].blob = -1;
            caps[t][s].rights = 0;
            caps[t][s].ptask = -1;
            caps[t][s].pslot = -1;
            gens[t][s] = 0;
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
            int s;
            task_used[t] = 1;
            for (s = 0; s < CAP_MAX_CAPS; s++)
                caps[t][s].used = 0;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b, s;
    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task])
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;
    for (b = 0; b < CAP_MAX_BLOBS; b++)
        if (!blobs[b].used)
            break;
    if (b == CAP_MAX_BLOBS)
        return -1;
    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (!caps[task][s].used)
            break;
    if (s == CAP_MAX_CAPS)
        return -1;
    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    caps[task][s].used = 1;
    caps[task][s].blob = b;
    caps[task][s].rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    caps[task][s].ptask = -1;
    caps[task][s].pslot = -1;
    gens[task][s]++; /* new generation: stale handles on this slot die */
    return make_handle(task, s);
}

int cap_blob_destroy(int task, int handle)
{
    int slot, b, t, s;
    slot = resolve(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    b = caps[task][slot].blob;
    if (b < 0 || !blobs[b].used)
        return -CAP_EINVAL;
    if (blobs[b].owner != task)
        return -CAP_EPERM;
    /* Invalidate every capability on this blob in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].used && caps[t][s].blob == b) {
                caps[t][s].used = 0;
                gens[t][s]++; /* old handle values stay unusable */
            }
        }
    }
    blobs[b].used = 0;
    blobs[b].owner = -1;
    blobs[b].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int slot, b;
    slot = resolve(task, handle);
    if (slot < 0)
        return (unsigned long)-1;
    b = caps[task][slot].blob;
    if (b < 0 || !blobs[b].used)
        return (unsigned long)-1;
    return blobs[b].size;
}

int cap_rights(int task, int handle)
{
    int slot;
    slot = resolve(task, handle);
    if (slot < 0)
        return -1;
    return caps[task][slot].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    int slot, b;
    slot = resolve(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    if (!(caps[task][slot].rights & CAP_READ))
        return -CAP_EPERM;
    b = caps[task][slot].blob;
    if (b < 0 || !blobs[b].used)
        return -CAP_EINVAL;
    if (off > blobs[b].size || len > blobs[b].size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == 0)
        return -CAP_EFAULT;
    {
        unsigned char *d = (unsigned char *)dst;
        unsigned long i;
        for (i = 0; i < len; i++)
            d[i] = blob_bytes[b][off + i];
    }
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    int slot, b;
    slot = resolve(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    if (!(caps[task][slot].rights & CAP_WRITE))
        return -CAP_EPERM;
    b = caps[task][slot].blob;
    if (b < 0 || !blobs[b].used)
        return -CAP_EINVAL;
    if (off > blobs[b].size || len > blobs[b].size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == 0)
        return -CAP_EFAULT;
    {
        const unsigned char *s = (const unsigned char *)src;
        unsigned long i;
        for (i = 0; i < len; i++)
            blob_bytes[b][off + i] = s[i];
    }
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int slot, s, b;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !task_used[to_task])
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;
    slot = resolve(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    if (!(caps[task][slot].rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~caps[task][slot].rights) != 0)
        return -CAP_EPERM;
    b = caps[task][slot].blob;
    if (b < 0 || !blobs[b].used)
        return -CAP_EINVAL;
    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (!caps[to_task][s].used)
            break;
    if (s == CAP_MAX_CAPS)
        return -CAP_ENOSPC;
    caps[to_task][s].used = 1;
    caps[to_task][s].blob = b;
    caps[to_task][s].rights = rights;
    caps[to_task][s].ptask = task;
    caps[to_task][s].pslot = slot;
    gens[to_task][s]++;
    return make_handle(to_task, s);
}

int cap_revoke(int task, int handle)
{
    int slot, t, s, changed;
    slot = resolve(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    /* Fixpoint: mark descendants whose parent is marked. The given
     * capability itself is never marked, so it survives. */
    do {
        changed = 0;
        for (t = 0; t < CAP_MAX_TASKS; t++) {
            for (s = 0; s < CAP_MAX_CAPS; s++) {
                cap_slot_t *c = &caps[t][s];
                if (!c->used)
                    continue;
                if (c->ptask < 0)
                    continue; /* root: derived from nobody */
                if (c->ptask == task && c->pslot == slot) {
                    c->used = 0;
                    gens[t][s]++;
                    changed = 1;
                    continue;
                }
                /* Parent chain: if the parent slot in the parent task is
                 * now unused but held this blob as a descendant, re-check
                 * transitively via re-scan (handled by fixpoint). */
                if (!caps[c->ptask][c->pslot].used &&
                    caps[c->ptask][c->pslot].blob == caps[task][slot].blob) {
                    c->used = 0;
                    gens[t][s]++;
                    changed = 1;
                }
            }
        }
    } while (changed);
    return 0;
}
