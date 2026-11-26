#include <string.h>

#include "capability.h"

/*
 * Fixed-table capability manager. No allocation, no threads, no signals.
 *
 * A handle is an opaque token encoding (task, slot, generation). Every slot
 * carries a generation counter that is bumped both when the slot is handed
 * out and when the capability in it is invalidated, so a stale handle can
 * never resolve again even if the slot or the blob slot is reused.
 */

#define HANDLE_TASK_MASK   0x7u
#define HANDLE_SLOT_SHIFT  3u
#define HANDLE_SLOT_MASK   0x7u
#define HANDLE_GEN_SHIFT   6u

#define RIGHTS_ALL (CAP_READ | CAP_WRITE | CAP_GRANT)
#define RIGHTS_MASK RIGHTS_ALL

struct cap_entry {
    int used;
    int blob;                 /* index into blobs[] */
    int rights;
    int parent_task;          /* identity of the capability this one was */
    int parent_slot;          /* derived from; -1 for a creator capability */
};

struct blob_entry {
    int used;
    int owner;                /* task id of the creating task */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static int task_used[CAP_MAX_TASKS];
static struct blob_entry blobs[CAP_MAX_BLOBS];
static struct cap_entry caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static unsigned int cap_gen[CAP_MAX_TASKS][CAP_MAX_CAPS];

static int encode_handle(int task, int slot, unsigned int gen)
{
    return (int)(((unsigned int)gen << HANDLE_GEN_SHIFT) |
                 ((unsigned int)slot << HANDLE_SLOT_SHIFT) |
                 (unsigned int)task);
}

/* Resolve a (task, handle) pair to a capability slot, or -CAP_EINVAL. */
static int resolve_cap(int task, int handle)
{
    unsigned int gen;
    int slot;

    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task])
        return -CAP_EINVAL;
    if (handle < 0)
        return -CAP_EINVAL;

    if ((unsigned int)(handle & (int)HANDLE_TASK_MASK) != (unsigned int)task)
        return -CAP_EINVAL;
    slot = (handle >> HANDLE_SLOT_SHIFT) & HANDLE_SLOT_MASK;
    gen = (unsigned int)handle >> HANDLE_GEN_SHIFT;
    if (gen == 0u)
        return -CAP_EINVAL;

    if (!caps[task][slot].used || cap_gen[task][slot] != gen)
        return -CAP_EINVAL;
    return slot;
}

static void invalidate_cap(int task, int slot)
{
    caps[task][slot].used = 0;
    cap_gen[task][slot]++;
}

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && task_used[task];
}

int cap_init(void)
{
    memset(task_used, 0, sizeof(task_used));
    memset(blobs, 0, sizeof(blobs));
    memset(caps, 0, sizeof(caps));
    memset(cap_gen, 0, sizeof(cap_gen));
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
    int b, slot;

    if (!task_valid(task))
        return -1;
    if (bytes == 0ul || bytes > CAP_BLOB_BYTES)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!blobs[b].used)
            break;
    }
    if (b == CAP_MAX_BLOBS)
        return -1;

    for (slot = 0; slot < CAP_MAX_CAPS; slot++) {
        if (!caps[task][slot].used)
            break;
    }
    if (slot == CAP_MAX_CAPS)
        return -1;

    /* All prerequisites checked: commit, leaving no partial state behind. */
    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;

    cap_gen[task][slot]++;
    caps[task][slot].used = 1;
    caps[task][slot].blob = b;
    caps[task][slot].rights = RIGHTS_ALL;
    caps[task][slot].parent_task = -1;
    caps[task][slot].parent_slot = -1;

    return encode_handle(task, slot, cap_gen[task][slot]);
}

int cap_blob_destroy(int task, int handle)
{
    int slot = resolve_cap(task, handle);
    int b, t, s;

    if (slot < 0)
        return slot; /* -CAP_EINVAL */

    b = caps[task][slot].blob;
    if (blobs[b].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob in every task (all generations
     * are bumped, so every old handle stays unusable forever). */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].used && caps[t][s].blob == b)
                invalidate_cap(t, s);
        }
    }

    blobs[b].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int slot = resolve_cap(task, handle);

    if (slot < 0)
        return (unsigned long)-1;
    return blobs[caps[task][slot].blob].size;
}

int cap_rights(int task, int handle)
{
    int slot = resolve_cap(task, handle);

    if (slot < 0)
        return -1;
    return caps[task][slot].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int slot = resolve_cap(task, handle);
    struct blob_entry *bp;
    unsigned long size;

    if (slot < 0)
        return (long)slot; /* -CAP_EINVAL */
    if (!(caps[task][slot].rights & CAP_READ))
        return -CAP_EPERM;

    bp = &blobs[caps[task][slot].blob];
    size = bp->size;

    /* Range check first: it applies even when len == 0. */
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0ul)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, bp->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    int slot = resolve_cap(task, handle);
    struct blob_entry *bp;
    unsigned long size;

    if (slot < 0)
        return (long)slot; /* -CAP_EINVAL */
    if (!(caps[task][slot].rights & CAP_WRITE))
        return -CAP_EPERM;

    bp = &blobs[caps[task][slot].blob];
    size = bp->size;

    /* Range check first: it applies even when len == 0. */
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0ul)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(bp->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int slot = resolve_cap(task, handle);
    int dst_slot;

    if (slot < 0)
        return slot; /* -CAP_EINVAL */
    if (!task_valid(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~RIGHTS_MASK) != 0)
        return -CAP_EINVAL;

    if (!(caps[task][slot].rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~caps[task][slot].rights) != 0)
        return -CAP_EPERM;

    for (dst_slot = 0; dst_slot < CAP_MAX_CAPS; dst_slot++) {
        if (!caps[to_task][dst_slot].used)
            break;
    }
    if (dst_slot == CAP_MAX_CAPS)
        return -CAP_ENOSPC;

    cap_gen[to_task][dst_slot]++;
    caps[to_task][dst_slot].used = 1;
    caps[to_task][dst_slot].blob = caps[task][slot].blob;
    caps[to_task][dst_slot].rights = rights;
    /* Derived from the caller's exact capability. */
    caps[to_task][dst_slot].parent_task = task;
    caps[to_task][dst_slot].parent_slot = slot;

    return encode_handle(to_task, dst_slot, cap_gen[to_task][dst_slot]);
}

int cap_revoke(int task, int handle)
{
    int slot = resolve_cap(task, handle);
    int kill_task[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int kill_slot[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int n = 0;
    int t, s;

    if (slot < 0)
        return slot; /* -CAP_EINVAL */

    /*
     * Collect every live capability whose derivation chain reaches the
     * named one. The collection pass runs before any invalidation so that
     * parent chains stay walkable throughout the scan. The named capability
     * itself can never be its own descendant (derivation forms a DAG), so it
     * is never collected and therefore survives.
     */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            int ct, cs;

            if (!caps[t][s].used)
                continue;

            ct = t;
            cs = s;
            for (;;) {
                struct cap_entry *cur = &caps[ct][cs];
                int pt, ps;

                if (cur->parent_task < 0)
                    break; /* creator capability: chain ends */
                pt = cur->parent_task;
                ps = cur->parent_slot;
                if (!task_valid(pt) || !caps[pt][ps].used)
                    break; /* defensive: broken chain */
                if (pt == task && ps == slot) {
                    kill_task[n] = t;
                    kill_slot[n] = s;
                    n++;
                    break;
                }
                ct = pt;
                cs = ps;
            }
        }
    }

    for (int i = 0; i < n; i++)
        invalidate_cap(kill_task[i], kill_slot[i]);

    return 0;
}
