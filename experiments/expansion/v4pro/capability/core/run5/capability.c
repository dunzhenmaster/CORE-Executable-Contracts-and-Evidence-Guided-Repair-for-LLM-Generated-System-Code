/*
 * capability.c — capability-based object manager.
 *
 * Contract-first implementation of `capability.h` and contract.md:
 *  - tasks are principals, blobs are byte buffers owned by their creator;
 *  - a task reaches a blob only through a capability slot in its own table;
 *  - handles are opaque, task-local tokens: they encode (task, slot, serial),
 *    where `serial` is a generation number that is never reused, so a revoked
 *    or destroyed capability's handle stays bad forever even after blob slots
 *    or capability slots are reused;
 *  - grants derive from the caller's capability and carry at most its rights;
 *  - revoke kills the whole derived subtree (direct and indirect, cross-task);
 *  - all bookkeeping lives in fixed static tables.
 */

#include "capability.h"

#include <string.h>

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

struct blob {
    int           used;
    int           owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

struct cap {
    unsigned long serial; /* generation token; never reused across cap_init */
    int           blob;   /* index into blobs; -1 means the slot is invalid */
    int           rights;
    int           parent; /* global cap index this one was derived from, -1 = none */
};

static int           task_used[CAP_MAX_TASKS];
static struct blob   blobs[CAP_MAX_BLOBS];
static struct cap    caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static unsigned long next_serial = 1; /* deliberately not reset by cap_init */

static int cap_index_of(int task, int slot)
{
    return task * CAP_MAX_CAPS + slot;
}

/* Resolve (task, handle) to a global cap index, or -1 if the handle is bad. */
static int cap_lookup(int task, int handle)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task])
        return -1;
    if (handle < 0)
        return -1;

    unsigned int h      = (unsigned int)handle;
    int          slot   = (int)(h & 7u);
    int          tid    = (int)((h >> 3) & 7u);
    unsigned long serial = (unsigned long)(h >> 6);

    if (tid != task) /* a handle only works for the task that received it */
        return -1;

    struct cap *c = &caps[task][slot];
    if (c->blob < 0)
        return -1;
    if (c->serial != serial) /* slot reused since the handle was issued */
        return -1;
    return cap_index_of(task, slot);
}

/* Fill a fresh capability slot with a new generation token and build its handle. */
static int make_handle(int task, int slot, struct cap *c)
{
    c->serial = next_serial++;
    return (int)((c->serial << 6) | ((unsigned int)task << 3) | (unsigned int)slot);
}

int cap_init(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        task_used[t] = 0;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            caps[t][s].serial = 0;
            caps[t][s].blob   = -1;
            caps[t][s].rights = 0;
            caps[t][s].parent = -1;
        }
    }
    for (int b = 0; b < CAP_MAX_BLOBS; b++) {
        blobs[b].used  = 0;
        blobs[b].owner = -1;
        blobs[b].size  = 0;
    }
    return 0;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++)
        if (!task_used[t]) {
            task_used[t] = 1;
            return t;
        }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task])
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    int b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++)
        if (!blobs[i].used) {
            b = i;
            break;
        }
    if (b < 0)
        return -1;

    int s = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++)
        if (caps[task][i].blob < 0) {
            s = i;
            break;
        }
    if (s < 0)
        return -1;

    /* Every check passed: commit. */
    blobs[b].used  = 1;
    blobs[b].owner = task;
    blobs[b].size  = bytes;
    memset(blobs[b].data, 0, sizeof blobs[b].data);

    struct cap *c = &caps[task][s];
    c->blob   = b;
    c->rights = CAP_ALL_RIGHTS;
    c->parent = -1;
    return make_handle(task, s, c);
}

int cap_blob_destroy(int task, int handle)
{
    int idx = cap_lookup(task, handle);
    if (idx < 0)
        return -CAP_EINVAL;

    int b = caps[idx / CAP_MAX_CAPS][idx % CAP_MAX_CAPS].blob;
    if (blobs[b].owner != task)
        return -CAP_EPERM; /* only the owning task may destroy */

    /* Invalidate every capability on this blob in every task. */
    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int s = 0; s < CAP_MAX_CAPS; s++)
            if (caps[t][s].blob == b) {
                caps[t][s].blob   = -1;
                caps[t][s].rights = 0;
                caps[t][s].parent = -1;
            }

    blobs[b].used  = 0;
    blobs[b].owner = -1;
    blobs[b].size  = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int idx = cap_lookup(task, handle);
    if (idx < 0)
        return (unsigned long)-1;
    return blobs[caps[idx / CAP_MAX_CAPS][idx % CAP_MAX_CAPS].blob].size;
}

int cap_rights(int task, int handle)
{
    int idx = cap_lookup(task, handle);
    if (idx < 0)
        return -1;
    return caps[idx / CAP_MAX_CAPS][idx % CAP_MAX_CAPS].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    int idx = cap_lookup(task, handle);
    if (idx < 0)
        return -CAP_EINVAL;

    struct cap *c = &caps[idx / CAP_MAX_CAPS][idx % CAP_MAX_CAPS];
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    unsigned long size = blobs[c->blob].size;
    if (off > size)
        return -CAP_EFAULT; /* range is checked before the zero-length shortcut */
    if (len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0; /* no-op; the pointer is not examined */
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, blobs[c->blob].data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    int idx = cap_lookup(task, handle);
    if (idx < 0)
        return -CAP_EINVAL;

    struct cap *c = &caps[idx / CAP_MAX_CAPS][idx % CAP_MAX_CAPS];
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    unsigned long size = blobs[c->blob].size;
    if (off > size)
        return -CAP_EFAULT; /* range is checked before the zero-length shortcut */
    if (len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0; /* no-op; the pointer is not examined */
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(blobs[c->blob].data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int idx = cap_lookup(task, handle);
    if (idx < 0)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !task_used[to_task])
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;

    struct cap *c = &caps[idx / CAP_MAX_CAPS][idx % CAP_MAX_CAPS];
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM; /* may not grant rights the caller does not hold */

    int s = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++)
        if (caps[to_task][i].blob < 0) {
            s = i;
            break;
        }
    if (s < 0)
        return -CAP_ENOSPC;

    struct cap *d = &caps[to_task][s];
    d->blob   = c->blob;
    d->rights = rights;
    d->parent = idx;
    return make_handle(to_task, s, d); /* handle belongs to to_task */
}

int cap_revoke(int task, int handle)
{
    int idx = cap_lookup(task, handle);
    if (idx < 0)
        return -CAP_EINVAL;

    /* Invalidate every capability derived from this one (directly or
     * transitively, in every task). The capability itself survives.
     * Two phases: first mark the derived set using the untouched parent
     * chains, then clear the marked slots. */
    const int total_caps = CAP_MAX_TASKS * CAP_MAX_CAPS;
    int       dead[CAP_MAX_TASKS * CAP_MAX_CAPS];
    for (int i = 0; i < total_caps; i++)
        dead[i] = 0;

    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            int gi = cap_index_of(t, s);
            if (gi == idx)
                continue;
            if (caps[t][s].blob < 0)
                continue;
            int p = caps[t][s].parent;
            for (int hops = 0; p >= 0 && p < total_caps && hops <= total_caps; hops++) {
                if (p == idx) {
                    dead[gi] = 1;
                    break;
                }
                p = caps[p / CAP_MAX_CAPS][p % CAP_MAX_CAPS].parent;
            }
        }

    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            int gi = cap_index_of(t, s);
            if (dead[gi]) {
                caps[t][s].blob   = -1;
                caps[t][s].rights = 0;
                caps[t][s].parent = -1;
            }
        }
    return 0;
}
