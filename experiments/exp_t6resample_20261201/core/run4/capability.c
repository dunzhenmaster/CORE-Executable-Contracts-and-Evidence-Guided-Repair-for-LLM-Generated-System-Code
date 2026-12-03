/*
 * Capability-based object manager.
 *
 * All bookkeeping lives in fixed-size tables owned by this translation unit.
 * No allocation, no threads, no signals, no filesystem, no atomics.
 *
 * Handles are opaque, task-local tokens: each installed capability gets a
 * process-wide unique, monotonically increasing id that is never reused, so a
 * revoked or invalidated handle value can never become valid again even when
 * the underlying table slot is recycled.
 */

#include "capability.h"

#include <string.h>

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

typedef struct {
    int in_use;
    int cap_id;   /* unique token handed to users; never reused */
    int blob;     /* owning blob table slot */
    int rights;   /* CAP_READ | CAP_WRITE | CAP_GRANT subset */
    int parent;   /* cap_id this one was derived from, or -1 for a root */
} cap_entry;

typedef struct {
    int in_use;
    cap_entry caps[CAP_MAX_CAPS];
} task_entry;

typedef struct {
    int in_use;
    int owner;                  /* task id of the creating task */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_entry;

static task_entry tasks[CAP_MAX_TASKS];
static blob_entry blobs[CAP_MAX_BLOBS];
static int next_cap_id;

/* Find the capability slot in `task` whose handle is `handle`. Returns the
 * slot index, or -1 when the handle is not valid for that task. */
static int find_cap(int task, int handle)
{
    int i;

    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].in_use)
        return -1;
    if (handle < 0)
        return -1;

    for (i = 0; i < CAP_MAX_CAPS; i++) {
        cap_entry *c = &tasks[task].caps[i];
        if (c->in_use && c->cap_id == handle)
            return i;
    }
    return -1;
}

/* First free slot in a task's capability table, or -1 if full. */
static int free_cap_slot(int task)
{
    int i;

    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (!tasks[task].caps[i].in_use)
            return i;
    }
    return -1;
}

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task].in_use;
}

/* Install a capability, consuming a fresh id. The caller has already verified
 * that a slot is available. */
static int install_cap(int task, int slot, int blob, int rights, int parent)
{
    cap_entry *c = &tasks[task].caps[slot];

    c->in_use = 1;
    c->cap_id = next_cap_id++;
    c->blob = blob;
    c->rights = rights;
    c->parent = parent;
    return c->cap_id;
}

int cap_init(void)
{
    memset(tasks, 0, sizeof tasks);
    memset(blobs, 0, sizeof blobs);
    next_cap_id = 0;
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].in_use) {
            tasks[t].in_use = 1;
            memset(tasks[t].caps, 0, sizeof tasks[t].caps);
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b;
    int slot;
    int blob_slot = -1;

    if (!task_valid(task))
        return -1;
    if (bytes == 0 || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    slot = free_cap_slot(task);
    if (slot < 0)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!blobs[b].in_use) {
            blob_slot = b;
            break;
        }
    }
    if (blob_slot < 0)
        return -1;

    blobs[blob_slot].in_use = 1;
    blobs[blob_slot].owner = task;
    blobs[blob_slot].size = bytes;
    memset(blobs[blob_slot].data, 0, sizeof blobs[blob_slot].data);

    return install_cap(task, slot, blob_slot, CAP_ALL_RIGHTS, -1);
}

int cap_blob_destroy(int task, int handle)
{
    int slot;
    int blob;
    int t;
    int i;

    slot = find_cap(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;

    blob = tasks[task].caps[slot].blob;
    if (!blobs[blob].in_use)
        return -CAP_EINVAL;
    if (blobs[blob].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].in_use)
            continue;
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            cap_entry *c = &tasks[t].caps[i];
            if (c->in_use && c->blob == blob)
                c->in_use = 0;
        }
    }

    blobs[blob].in_use = 0;
    blobs[blob].owner = -1;
    blobs[blob].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int slot = find_cap(task, handle);

    if (slot < 0)
        return (unsigned long)-1;
    return blobs[tasks[task].caps[slot].blob].size;
}

int cap_rights(int task, int handle)
{
    int slot = find_cap(task, handle);

    if (slot < 0)
        return -1;
    return tasks[task].caps[slot].rights;
}

static int range_ok(int task, int slot, unsigned long off, unsigned long len)
{
    unsigned long size = blobs[tasks[task].caps[slot].blob].size;

    if (off > size)
        return 0;
    if (len > size - off)
        return 0;
    return 1;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int slot = find_cap(task, handle);
    int blob;

    if (slot < 0)
        return -CAP_EINVAL;
    if (!(tasks[task].caps[slot].rights & CAP_READ))
        return -CAP_EPERM;
    if (!range_ok(task, slot, off, len))
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    blob = tasks[task].caps[slot].blob;
    memcpy(dst, blobs[blob].data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    int slot = find_cap(task, handle);
    int blob;

    if (slot < 0)
        return -CAP_EINVAL;
    if (!(tasks[task].caps[slot].rights & CAP_WRITE))
        return -CAP_EPERM;
    if (!range_ok(task, slot, off, len))
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    blob = tasks[task].caps[slot].blob;
    memcpy(blobs[blob].data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int slot;
    int parent_id;
    int blob;
    int dst_slot;

    slot = find_cap(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    if (!task_valid(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;

    if (!(tasks[task].caps[slot].rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~tasks[task].caps[slot].rights) != 0)
        return -CAP_EPERM;

    dst_slot = free_cap_slot(to_task);
    if (dst_slot < 0)
        return -CAP_ENOSPC;

    parent_id = tasks[task].caps[slot].cap_id;
    blob = tasks[task].caps[slot].blob;
    return install_cap(to_task, dst_slot, blob, rights, parent_id);
}

/* Invalidate `root_id`'s whole derived subtree (the root itself lives on).
 * Every valid capability keeps an intact parent chain, so a fixpoint sweep over
 * the parent links is exact. */
static void revoke_subtree(int root_id)
{
    int revoked[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int nrev = 0;
    int changed = 1;
    int t;
    int i;
    int k;

    revoked[nrev++] = root_id;

    while (changed) {
        changed = 0;
        for (t = 0; t < CAP_MAX_TASKS; t++) {
            if (!tasks[t].in_use)
                continue;
            for (i = 0; i < CAP_MAX_CAPS; i++) {
                cap_entry *c = &tasks[t].caps[i];
                int hit = 0;

                if (!c->in_use || c->cap_id == root_id)
                    continue;
                for (k = 0; k < nrev; k++) {
                    if (revoked[k] == c->parent) {
                        hit = 1;
                        break;
                    }
                }
                if (hit) {
                    c->in_use = 0;
                    if (nrev < (int)(sizeof revoked / sizeof revoked[0]))
                        revoked[nrev++] = c->cap_id;
                    changed = 1;
                }
            }
        }
    }
}

int cap_revoke(int task, int handle)
{
    int slot = find_cap(task, handle);

    if (slot < 0)
        return -CAP_EINVAL;

    revoke_subtree(tasks[task].caps[slot].cap_id);
    return 0;
}
