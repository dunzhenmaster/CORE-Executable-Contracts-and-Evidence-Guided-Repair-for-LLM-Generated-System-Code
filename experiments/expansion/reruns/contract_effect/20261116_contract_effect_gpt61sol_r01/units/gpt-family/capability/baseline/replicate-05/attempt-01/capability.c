#include "capability.h"

#include <limits.h>
#include <string.h>

#define TOTAL_CAPS (CAP_MAX_TASKS * CAP_MAX_CAPS)
#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

struct blob_entry {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

struct cap_entry {
    int used;
    int token;
    int blob;
    int rights;
    int parent;
};

static int tasks[CAP_MAX_TASKS];
static struct blob_entry blobs[CAP_MAX_BLOBS];
static struct cap_entry caps[TOTAL_CAPS];
/* Tokens are never recycled, including across resets. Exhaustion fails cleanly. */
static int next_token;
static int tokens_exhausted;

static int valid_task(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task];
}

static int find_cap(int task, int handle)
{
    int i;
    if (!valid_task(task) || handle < 0)
        return -1;
    for (i = task * CAP_MAX_CAPS; i < (task + 1) * CAP_MAX_CAPS; ++i) {
        if (caps[i].used && caps[i].token == handle)
            return i;
    }
    return -1;
}

static int free_cap(int task)
{
    int i;
    for (i = task * CAP_MAX_CAPS; i < (task + 1) * CAP_MAX_CAPS; ++i) {
        if (!caps[i].used)
            return i;
    }
    return -1;
}

static int install_cap(int slot, int blob, int rights, int parent)
{
    int token = next_token;
    if (token == INT_MAX)
        tokens_exhausted = 1;
    else
        ++next_token;
    caps[slot].token = token;
    caps[slot].blob = blob;
    caps[slot].rights = rights;
    caps[slot].parent = parent;
    caps[slot].used = 1;
    return token;
}

int cap_init(void)
{
    int i;
    for (i = 0; i < CAP_MAX_TASKS; ++i)
        tasks[i] = 0;
    for (i = 0; i < CAP_MAX_BLOBS; ++i)
        blobs[i].used = 0;
    for (i = 0; i < TOTAL_CAPS; ++i)
        caps[i].used = 0;
    return 0;
}

int cap_task_create(void)
{
    int i;
    for (i = 0; i < CAP_MAX_TASKS; ++i) {
        if (!tasks[i]) {
            tasks[i] = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int slot, b;
    if (!valid_task(task) || bytes == 0 || bytes > CAP_BLOB_BYTES ||
        tokens_exhausted)
        return -1;
    slot = free_cap(task);
    if (slot < 0)
        return -1;
    for (b = 0; b < CAP_MAX_BLOBS; ++b) {
        if (!blobs[b].used) {
            blobs[b].used = 1;
            blobs[b].owner = task;
            blobs[b].size = bytes;
            return install_cap(slot, b, ALL_RIGHTS, -1);
        }
    }
    return -1;
}

int cap_blob_destroy(int task, int handle)
{
    int slot = find_cap(task, handle);
    int b, i;
    if (slot < 0)
        return -CAP_EINVAL;
    b = caps[slot].blob;
    if (blobs[b].owner != task)
        return -CAP_EPERM;
    for (i = 0; i < TOTAL_CAPS; ++i) {
        if (caps[i].used && caps[i].blob == b)
            caps[i].used = 0;
    }
    blobs[b].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int slot = find_cap(task, handle);
    if (slot < 0)
        return (unsigned long)-1;
    return blobs[caps[slot].blob].size;
}

int cap_rights(int task, int handle)
{
    int slot = find_cap(task, handle);
    return slot < 0 ? -1 : caps[slot].rights;
}

static int access_check(int task, int handle, unsigned long off,
                        const void *ptr, unsigned long len, int right)
{
    int slot = find_cap(task, handle);
    unsigned long size;
    if (slot < 0)
        return -CAP_EINVAL;
    if (!(caps[slot].rights & right))
        return -CAP_EPERM;
    size = blobs[caps[slot].blob].size;
    /* Subtraction after checking off prevents unsigned wraparound. */
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len != 0 && ptr == NULL)
        return -CAP_EFAULT;
    return slot;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int slot = access_check(task, handle, off, dst, len, CAP_READ);
    if (slot < 0)
        return slot;
    if (len != 0)
        memmove(dst, blobs[caps[slot].blob].data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    int slot = access_check(task, handle, off, src, len, CAP_WRITE);
    if (slot < 0)
        return slot;
    if (len != 0)
        memmove(blobs[caps[slot].blob].data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int source = find_cap(task, handle);
    int slot;
    if (source < 0 || !valid_task(to_task) || rights == 0 ||
        (rights & ~ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(caps[source].rights & CAP_GRANT) ||
        (rights & ~caps[source].rights) != 0)
        return -CAP_EPERM;
    slot = free_cap(to_task);
    if (slot < 0 || tokens_exhausted)
        return -CAP_ENOSPC;
    return install_cap(slot, caps[source].blob, rights, source);
}

int cap_revoke(int task, int handle)
{
    int source = find_cap(task, handle);
    unsigned char removed[TOTAL_CAPS] = {0};
    int changed, i;
    if (source < 0)
        return -CAP_EINVAL;
    /* Mark the full subtree before freeing any slot: parent links refer to
       live slots, and must not be lost partway through the traversal. */
    do {
        changed = 0;
        for (i = 0; i < TOTAL_CAPS; ++i) {
            int parent;
            if (!caps[i].used || i == source || removed[i])
                continue;
            parent = caps[i].parent;
            if (parent == source || (parent >= 0 && removed[parent])) {
                removed[i] = 1;
                changed = 1;
            }
        }
    } while (changed);
    for (i = 0; i < TOTAL_CAPS; ++i) {
        if (removed[i])
            caps[i].used = 0;
    }
    return 0;
}
