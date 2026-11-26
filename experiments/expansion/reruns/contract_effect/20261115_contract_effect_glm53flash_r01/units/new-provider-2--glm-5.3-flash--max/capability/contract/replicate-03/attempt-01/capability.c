/*
 * capability.c — capability-based object manager (microkernel style).
 *
 * Authoritative spec: contract.md. Implementation notes:
 *
 * - All bookkeeping lives in fixed tables and module statics; no system
 *   allocator, no threads, no signals, no atomics, no filesystem.
 *
 * - Handles are opaque tokens with globally unique values handed out from a
 *   monotonic counter. They are never reused, so a revoked or destroyed
 *   handle value can never match a capability again, even after a capability
 *   slot or a blob slot is recycled (permanence of invalidation).
 *
 * - Handles are task-local: resolving (task, handle) searches only that
 *   task's own capability table for the token value, never a raw slot index.
 *   The same value under another task id is simply a bad handle, even if that
 *   task holds one of its own capabilities in the same-numbered slot.
 *
 * - Every capability records the handle of the capability it derives from
 *   (parent) plus the blob generation it was cut against. Revocation flood
 *   fills the derivation graph transitively across all tasks; blob destroy
 *   kills every capability pointing at the blob, in every task.
 */

#include "capability.h"

#include <string.h>

#define RIGHTS_ALL  (CAP_READ | CAP_WRITE | CAP_GRANT)
#define RIGHTS_MASK RIGHTS_ALL

/* One slot in a task's capability table. */
struct cap {
    int in_use;
    int handle;                /* the token handed to the owning task */
    int blob;                  /* blob slot this capability designates */
    unsigned long blob_epoch;  /* blob generation the capability was cut against */
    int rights;
    int parent;                /* handle of the capability this derives from; 0 = root */
};

struct task {
    int in_use;
    struct cap caps[CAP_MAX_CAPS];
};

struct blob {
    int in_use;
    unsigned long epoch;       /* bumped on every (re)allocation; stale caps cannot match */
    unsigned long size;
    int owner;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct task tasks[CAP_MAX_TASKS];
static struct blob blobs[CAP_MAX_BLOBS];
static int next_handle;        /* monotonic token source; reset only by cap_init */

int cap_init(void)
{
    memset(tasks, 0, sizeof tasks);
    memset(blobs, 0, sizeof blobs);
    next_handle = 1;
    return 0;
}

int cap_task_create(void)
{
    for (int i = 0; i < CAP_MAX_TASKS; i++) {
        if (!tasks[i].in_use) {
            memset(&tasks[i], 0, sizeof tasks[i]);
            tasks[i].in_use = 1;
            return i;
        }
    }
    return -1;
}

/* The blob a capability designates, or NULL if that blob is gone. The epoch
 * check guarantees permanence even against blob slot reuse. */
static struct blob *blob_of(const struct cap *c)
{
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS)
        return 0;
    struct blob *b = &blobs[c->blob];
    if (!b->in_use || b->epoch != c->blob_epoch)
        return 0;
    return b;
}

/* Resolve (task, handle) to a live capability. Handles are task-local tokens:
 * the value must have been handed to exactly this task. A slot number in
 * another task's table is irrelevant; only the token value is matched. */
static struct cap *lookup_cap(int task, int handle)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].in_use)
        return 0;
    if (handle <= 0)
        return 0;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        struct cap *c = &tasks[task].caps[i];
        if (c->in_use && c->handle == handle && blob_of(c))
            return c;
    }
    return 0;
}

static struct cap *free_cap_slot(int task)
{
    for (int i = 0; i < CAP_MAX_CAPS; i++)
        if (!tasks[task].caps[i].in_use)
            return &tasks[task].caps[i];
    return 0;
}

static void cap_clear(struct cap *c)
{
    memset(c, 0, sizeof *c);
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].in_use)
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    /* Both a blob slot and a capability slot are needed; check before
     * committing anything so a failure leaves no partial state. */
    struct cap *slot = free_cap_slot(task);
    int bslot = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].in_use) {
            bslot = i;
            break;
        }
    }
    if (!slot || bslot < 0)
        return -1;

    struct blob *b = &blobs[bslot];
    b->in_use = 1;
    b->epoch++;
    b->size = bytes;
    b->owner = task;
    memset(b->data, 0, sizeof b->data);

    slot->in_use = 1;
    slot->handle = next_handle++;
    slot->blob = bslot;
    slot->blob_epoch = b->epoch;
    slot->rights = RIGHTS_ALL;
    slot->parent = 0;
    return slot->handle;
}

int cap_blob_destroy(int task, int handle)
{
    struct cap *c = lookup_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;
    struct blob *b = blob_of(c);
    if (!b)
        return -CAP_EINVAL;
    if (b->owner != task)
        return -CAP_EPERM;     /* ownership decides here, not rights */

    int bslot = c->blob;
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].in_use)
            continue;
        for (int i = 0; i < CAP_MAX_CAPS; i++) {
            struct cap *d = &tasks[t].caps[i];
            if (d->in_use && d->blob == bslot)
                cap_clear(d);  /* every capability on the blob dies, owner's too */
        }
    }
    b->in_use = 0;
    b->owner = -1;
    b->epoch++;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct cap *c = lookup_cap(task, handle);
    if (!c)
        return (unsigned long)-1;
    struct blob *b = blob_of(c);
    if (!b)
        return (unsigned long)-1;
    return b->size;
}

int cap_rights(int task, int handle)
{
    struct cap *c = lookup_cap(task, handle);
    if (!c)
        return -1;
    return c->rights;
}

static long xfer(int task, int handle, unsigned long off, void *buf,
                 unsigned long len, int writing)
{
    struct cap *c = lookup_cap(task, handle);
    if (!c)
        return -(long)CAP_EINVAL;
    if (!(c->rights & (writing ? CAP_WRITE : CAP_READ)))
        return -(long)CAP_EPERM;
    struct blob *b = blob_of(c);
    if (!b)
        return -(long)CAP_EINVAL;

    /* Range check first: off <= size and off + len <= size, computed
     * overflow-free. It precedes the zero-length short-circuit, so
     * off > size fails with -CAP_EFAULT even when len == 0. */
    if (off > b->size || len > b->size - off)
        return -(long)CAP_EFAULT;
    if (len == 0)
        return 0;              /* transfers nothing; pointer not examined */
    if (!buf)
        return -(long)CAP_EFAULT;

    if (writing)
        memcpy(b->data + off, buf, len);
    else
        memcpy(buf, b->data + off, len);
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    return xfer(task, handle, off, dst, len, 0);
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    return xfer(task, handle, off, (void *)src, len, 1);
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct cap *c = lookup_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !tasks[to_task].in_use)
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~RIGHTS_MASK))
        return -CAP_EINVAL;    /* empty or names undefined bits: bad argument */
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;     /* caller has no authority to grant at all */
    if (rights & ~c->rights)
        return -CAP_EPERM;     /* may not confer rights the caller does not hold */

    struct cap *slot = free_cap_slot(to_task);
    if (!slot)
        return -CAP_ENOSPC;
    struct blob *b = blob_of(c);
    if (!b)
        return -CAP_EINVAL;

    slot->in_use = 1;
    slot->handle = next_handle++;
    slot->blob = c->blob;
    slot->blob_epoch = b->epoch;
    slot->rights = rights;
    slot->parent = c->handle;  /* derived from the caller's capability */
    return slot->handle;
}

int cap_revoke(int task, int handle)
{
    struct cap *c = lookup_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;

    int target = c->handle;

    /* Flood fill the derivation graph: every capability whose parent is (directly
     * or transitively) the target is doomed, in every task; the target itself
     * survives. Handles are globally unique, so parent links are unambiguous,
     * and a live capability's parent chain consists of live capabilities. */
    int doomed[CAP_MAX_TASKS * CAP_MAX_CAPS + 1];
    int n = 0;
    doomed[n++] = target;
    int changed = 1;
    while (changed) {
        changed = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            if (!tasks[t].in_use)
                continue;
            for (int i = 0; i < CAP_MAX_CAPS; i++) {
                struct cap *d = &tasks[t].caps[i];
                if (!d->in_use || d->parent == 0 || d->handle == target)
                    continue;
                int member = 0;
                int child = 0;
                for (int k = 0; k < n; k++) {
                    if (doomed[k] == d->handle) {
                        member = 1;
                        break;
                    }
                    if (doomed[k] == d->parent)
                        child = 1;
                }
                if (member || !child)
                    continue;
                if (n < (int)(sizeof doomed / sizeof doomed[0])) {
                    doomed[n++] = d->handle;
                    changed = 1;
                }
            }
        }
    }

    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].in_use)
            continue;
        for (int i = 0; i < CAP_MAX_CAPS; i++) {
            struct cap *d = &tasks[t].caps[i];
            if (!d->in_use || d->handle == target)
                continue;
            for (int k = 0; k < n; k++) {
                if (doomed[k] == d->handle) {
                    cap_clear(d);
                    break;
                }
            }
        }
    }
    return 0;
}
