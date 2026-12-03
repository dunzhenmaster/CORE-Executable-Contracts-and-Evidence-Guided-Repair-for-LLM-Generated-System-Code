#include "capability.h"

#include <string.h>

#define CAP_TOTAL     (CAP_MAX_TASKS * CAP_MAX_CAPS)
#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

/*
 * Every capability lives in a fixed slot of its owning task's table. Handles are
 * opaque, globally unique tokens; a slot remembers the token it was issued with,
 * so a lookup is "find the slot of this task carrying this token". Because tokens
 * are never reused, an invalidated or revoked handle can never be mistaken for a
 * later capability even after its slot is recycled.
 */
typedef struct {
    int used;
    int handle;
    int blob;    /* index into blobs */
    int rights;
    int parent;  /* index into caps of the capability this was derived from, or -1 */
} cap_entry;

typedef struct {
    int used;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
    int owner;
} blob_entry;

static int tasks[CAP_MAX_TASKS];
static blob_entry blobs[CAP_MAX_BLOBS];
static cap_entry caps[CAP_TOTAL];
static int next_handle = 1;

static int task_ok(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task];
}

static int handle_in_use(int h)
{
    int i;
    for (i = 0; i < CAP_TOTAL; i++)
        if (caps[i].used && caps[i].handle == h)
            return 1;
    return 0;
}

static int alloc_handle(void)
{
    for (;;) {
        int h = next_handle;
        next_handle = (next_handle >= 0x7FFFFFFE) ? 1 : next_handle + 1;
        if (h > 0 && !handle_in_use(h))
            return h;
    }
}

static void clear_cap(int idx)
{
    caps[idx].used = 0;
    caps[idx].handle = 0;
    caps[idx].blob = -1;
    caps[idx].rights = 0;
    caps[idx].parent = -1;
}

/* Locate the capability slot of `task` holding `handle`. */
static int find_cap(int task, int handle, int *out_idx)
{
    int base, i;

    if (!task_ok(task) || handle < 0)
        return 0;
    base = task * CAP_MAX_CAPS;
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (caps[base + i].used && caps[base + i].handle == handle) {
            if (out_idx)
                *out_idx = base + i;
            return 1;
        }
    }
    return 0;
}

static int free_cap_slot(int task)
{
    int base = task * CAP_MAX_CAPS, i;

    for (i = 0; i < CAP_MAX_CAPS; i++)
        if (!caps[base + i].used)
            return base + i;
    return -1;
}

static int free_blob_slot(void)
{
    int i;
    for (i = 0; i < CAP_MAX_BLOBS; i++)
        if (!blobs[i].used)
            return i;
    return -1;
}

int cap_init(void)
{
    int i;

    for (i = 0; i < CAP_MAX_TASKS; i++)
        tasks[i] = 0;
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        blobs[i].used = 0;
        blobs[i].size = 0;
        blobs[i].owner = -1;
        memset(blobs[i].data, 0, CAP_BLOB_BYTES);
    }
    for (i = 0; i < CAP_TOTAL; i++)
        clear_cap(i);
    return 0;
}

int cap_task_create(void)
{
    int i;

    for (i = 0; i < CAP_MAX_TASKS; i++) {
        if (!tasks[i]) {
            tasks[i] = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b, slot;

    if (!task_ok(task))
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;
    slot = free_cap_slot(task);
    if (slot < 0)
        return -1;
    b = free_blob_slot();
    if (b < 0)
        return -1;

    blobs[b].used = 1;
    blobs[b].size = bytes;
    blobs[b].owner = task;
    memset(blobs[b].data, 0, CAP_BLOB_BYTES);

    caps[slot].used = 1;
    caps[slot].handle = alloc_handle();
    caps[slot].blob = b;
    caps[slot].rights = CAP_ALL_RIGHTS;
    caps[slot].parent = -1;
    return caps[slot].handle;
}

/* Mark the subtree rooted at root_idx and drop every marked capability except
 * (optionally) the root itself. */
static void revoke_subtree(int root_idx, int keep_root)
{
    int marked[CAP_TOTAL];
    int i, changed;

    memset(marked, 0, sizeof marked);
    marked[root_idx] = 1;
    do {
        changed = 0;
        for (i = 0; i < CAP_TOTAL; i++) {
            int p;
            if (!caps[i].used || marked[i])
                continue;
            p = caps[i].parent;
            if (p >= 0 && p < CAP_TOTAL && marked[p]) {
                marked[i] = 1;
                changed = 1;
            }
        }
    } while (changed);

    for (i = 0; i < CAP_TOTAL; i++) {
        if (!marked[i] || (keep_root && i == root_idx))
            continue;
        clear_cap(i);
    }
}

int cap_blob_destroy(int task, int handle)
{
    int idx, b, i;

    if (!find_cap(task, handle, &idx))
        return -CAP_EINVAL;
    b = caps[idx].blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !blobs[b].used)
        return -CAP_EINVAL;
    if (blobs[b].owner != task)
        return -CAP_EPERM;

    for (i = 0; i < CAP_TOTAL; i++)
        if (caps[i].used && caps[i].blob == b)
            clear_cap(i);

    blobs[b].used = 0;
    blobs[b].size = 0;
    blobs[b].owner = -1;
    memset(blobs[b].data, 0, CAP_BLOB_BYTES);
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int idx, b;

    if (!find_cap(task, handle, &idx))
        return (unsigned long)-1;
    b = caps[idx].blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !blobs[b].used)
        return (unsigned long)-1;
    return blobs[b].size;
}

int cap_rights(int task, int handle)
{
    int idx;

    if (!find_cap(task, handle, &idx))
        return -1;
    return caps[idx].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    int idx, b;

    if (!find_cap(task, handle, &idx))
        return -CAP_EINVAL;
    if (!(caps[idx].rights & CAP_READ))
        return -CAP_EPERM;
    b = caps[idx].blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !blobs[b].used)
        return -CAP_EINVAL;
    if (off > blobs[b].size || len > blobs[b].size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!dst)
        return -CAP_EFAULT;
    memcpy(dst, blobs[b].data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    int idx, b;

    if (!find_cap(task, handle, &idx))
        return -CAP_EINVAL;
    if (!(caps[idx].rights & CAP_WRITE))
        return -CAP_EPERM;
    b = caps[idx].blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !blobs[b].used)
        return -CAP_EINVAL;
    if (off > blobs[b].size || len > blobs[b].size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!src)
        return -CAP_EFAULT;
    memcpy(blobs[b].data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int idx, slot;

    if (!find_cap(task, handle, &idx))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(caps[idx].rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~caps[idx].rights) != 0)
        return -CAP_EPERM;
    if (!task_ok(to_task))
        return -CAP_EINVAL;
    slot = free_cap_slot(to_task);
    if (slot < 0)
        return -CAP_ENOSPC;

    caps[slot].used = 1;
    caps[slot].handle = alloc_handle();
    caps[slot].blob = caps[idx].blob;
    caps[slot].rights = rights;
    caps[slot].parent = idx;
    return caps[slot].handle;
}

int cap_revoke(int task, int handle)
{
    int idx;

    if (!find_cap(task, handle, &idx))
        return -CAP_EINVAL;
    revoke_subtree(idx, 1);
    return 0;
}
