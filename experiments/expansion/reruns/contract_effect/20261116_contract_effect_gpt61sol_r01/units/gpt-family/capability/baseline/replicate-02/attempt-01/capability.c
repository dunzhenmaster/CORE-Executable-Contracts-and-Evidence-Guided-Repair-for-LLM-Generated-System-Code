#include "capability.h"
#include <limits.h>

#define TOTAL_CAPS (CAP_MAX_TASKS * CAP_MAX_CAPS)
#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

struct capability_entry {
    int active;
    int handle;
    int blob;
    int rights;
    int parent;
};

struct blob_entry {
    int active;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static int tasks[CAP_MAX_TASKS];
static struct capability_entry caps[TOTAL_CAPS];
static struct blob_entry blobs[CAP_MAX_BLOBS];
/* Never recycle tokens, including across resets. Exhaustion fails cleanly. */
static unsigned int next_handle;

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
        if (caps[i].active && caps[i].handle == handle)
            return i;
    }
    return -1;
}

static int free_cap(int task)
{
    int i;
    for (i = task * CAP_MAX_CAPS; i < (task + 1) * CAP_MAX_CAPS; ++i) {
        if (!caps[i].active)
            return i;
    }
    return -1;
}

static int new_handle(void)
{
    if (next_handle > (unsigned int)INT_MAX)
        return -1;
    return (int)next_handle++;
}

int cap_init(void)
{
    int i;
    for (i = 0; i < CAP_MAX_TASKS; ++i)
        tasks[i] = 0;
    for (i = 0; i < TOTAL_CAPS; ++i)
        caps[i] = (struct capability_entry){0};
    for (i = 0; i < CAP_MAX_BLOBS; ++i)
        blobs[i] = (struct blob_entry){0};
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
    int slot, blob, handle;
    if (!valid_task(task) || bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;
    slot = free_cap(task);
    if (slot < 0)
        return -1;
    for (blob = 0; blob < CAP_MAX_BLOBS; ++blob) {
        if (!blobs[blob].active)
            break;
    }
    if (blob == CAP_MAX_BLOBS)
        return -1;
    handle = new_handle();
    if (handle < 0)
        return -1;
    blobs[blob].active = 1;
    blobs[blob].owner = task;
    blobs[blob].size = bytes;
    caps[slot] = (struct capability_entry){1, handle, blob, ALL_RIGHTS, -1};
    return handle;
}

int cap_blob_destroy(int task, int handle)
{
    int slot = find_cap(task, handle);
    int blob, i;
    if (slot < 0)
        return -CAP_EINVAL;
    blob = caps[slot].blob;
    if (blobs[blob].owner != task)
        return -CAP_EPERM;
    for (i = 0; i < TOTAL_CAPS; ++i) {
        if (caps[i].active && caps[i].blob == blob)
            caps[i].active = 0;
    }
    blobs[blob].active = 0;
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

static int check_access(int task, int handle, unsigned long off,
                        const void *ptr, unsigned long len, int right)
{
    int slot = find_cap(task, handle);
    unsigned long size;
    if (slot < 0)
        return -CAP_EINVAL;
    if (!(caps[slot].rights & right))
        return -CAP_EPERM;
    size = blobs[caps[slot].blob].size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len != 0 && ptr == NULL)
        return -CAP_EFAULT;
    return slot;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int slot = check_access(task, handle, off, dst, len, CAP_READ);
    unsigned long i;
    unsigned char *out = dst;
    if (slot < 0)
        return slot;
    for (i = 0; i < len; ++i)
        out[i] = blobs[caps[slot].blob].data[off + i];
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    int slot = check_access(task, handle, off, src, len, CAP_WRITE);
    unsigned long i;
    const unsigned char *in = src;
    if (slot < 0)
        return slot;
    for (i = 0; i < len; ++i)
        blobs[caps[slot].blob].data[off + i] = in[i];
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int source = find_cap(task, handle);
    int slot, token;
    if (source < 0 || !valid_task(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(caps[source].rights & CAP_GRANT) ||
        (rights & ~caps[source].rights) != 0)
        return -CAP_EPERM;
    slot = free_cap(to_task);
    if (slot < 0)
        return -CAP_ENOSPC;
    token = new_handle();
    if (token < 0)
        return -CAP_ENOSPC;
    caps[slot] = (struct capability_entry){
        1, token, caps[source].blob, rights, source
    };
    return token;
}

int cap_revoke(int task, int handle)
{
    int source = find_cap(task, handle);
    int marked[TOTAL_CAPS] = {0};
    int changed, i;
    if (source < 0)
        return -CAP_EINVAL;
    /* Mark the whole subtree before freeing any node or reusing any slot. */
    marked[source] = 1;
    do {
        changed = 0;
        for (i = 0; i < TOTAL_CAPS; ++i) {
            if (caps[i].active && !marked[i] && caps[i].parent >= 0 &&
                marked[caps[i].parent]) {
                marked[i] = 1;
                changed = 1;
            }
        }
    } while (changed);
    for (i = 0; i < TOTAL_CAPS; ++i) {
        if (i != source && marked[i])
            caps[i].active = 0;
    }
    return 0;
}
