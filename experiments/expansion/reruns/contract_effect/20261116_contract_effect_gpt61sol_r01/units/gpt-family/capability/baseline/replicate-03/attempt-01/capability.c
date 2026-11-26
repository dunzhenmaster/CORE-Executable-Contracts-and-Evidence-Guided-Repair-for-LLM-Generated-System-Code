#include "capability.h"
#include <limits.h>

#define CAP_COUNT (CAP_MAX_TASKS * CAP_MAX_CAPS)
#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

struct blob_entry {
    int active;
    int owner;
    unsigned long size;
    unsigned char bytes[CAP_BLOB_BYTES];
};

struct capability_entry {
    int active;
    int handle;
    int blob;
    int rights;
    int parent;
};

static int tasks[CAP_MAX_TASKS];
static struct blob_entry blobs[CAP_MAX_BLOBS];
static struct capability_entry caps[CAP_COUNT];
/* Never recycle tokens, including across resets. Stop rather than wrap. */
static unsigned int next_handle;

static int valid_task(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task];
}

static int lookup(int task, int handle)
{
    int i;
    if (!valid_task(task) || handle < 0)
        return -1;
    for (i = task * CAP_MAX_CAPS; i < (task + 1) * CAP_MAX_CAPS; ++i)
        if (caps[i].active && caps[i].handle == handle)
            return i;
    return -1;
}

static int free_cap(int task)
{
    int i;
    for (i = task * CAP_MAX_CAPS; i < (task + 1) * CAP_MAX_CAPS; ++i)
        if (!caps[i].active)
            return i;
    return -1;
}

static int install(int slot, int blob, int rights, int parent)
{
    int handle;
    if (next_handle > (unsigned int)INT_MAX)
        return -CAP_ENOSPC;
    handle = (int)next_handle++;
    caps[slot].active = 1;
    caps[slot].handle = handle;
    caps[slot].blob = blob;
    caps[slot].rights = rights;
    caps[slot].parent = parent;
    return handle;
}

int cap_init(void)
{
    int i;
    for (i = 0; i < CAP_MAX_TASKS; ++i)
        tasks[i] = 0;
    for (i = 0; i < CAP_MAX_BLOBS; ++i)
        blobs[i] = (struct blob_entry){0};
    for (i = 0; i < CAP_COUNT; ++i)
        caps[i] = (struct capability_entry){0};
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
    int b, slot, handle;
    if (!valid_task(task) || bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;
    slot = free_cap(task);
    if (slot < 0)
        return -1;
    for (b = 0; b < CAP_MAX_BLOBS; ++b)
        if (!blobs[b].active)
            break;
    if (b == CAP_MAX_BLOBS)
        return -1;
    handle = install(slot, b, ALL_RIGHTS, -1);
    if (handle < 0)
        return -1;
    blobs[b].active = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    return handle;
}

int cap_blob_destroy(int task, int handle)
{
    int i, b, slot = lookup(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    b = caps[slot].blob;
    if (blobs[b].owner != task)
        return -CAP_EPERM;
    for (i = 0; i < CAP_COUNT; ++i)
        if (caps[i].active && caps[i].blob == b)
            caps[i].active = 0;
    blobs[b].active = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int slot = lookup(task, handle);
    if (slot < 0)
        return (unsigned long)-1;
    return blobs[caps[slot].blob].size;
}

int cap_rights(int task, int handle)
{
    int slot = lookup(task, handle);
    return slot < 0 ? -1 : caps[slot].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int slot = lookup(task, handle);
    unsigned long i;
    struct blob_entry *b;
    unsigned char *out = dst;
    if (slot < 0)
        return -CAP_EINVAL;
    if (!(caps[slot].rights & CAP_READ))
        return -CAP_EPERM;
    b = &blobs[caps[slot].blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!dst)
        return -CAP_EFAULT;
    for (i = 0; i < len; ++i)
        out[i] = b->bytes[off + i];
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    int slot = lookup(task, handle);
    unsigned long i;
    struct blob_entry *b;
    const unsigned char *in = src;
    if (slot < 0)
        return -CAP_EINVAL;
    if (!(caps[slot].rights & CAP_WRITE))
        return -CAP_EPERM;
    b = &blobs[caps[slot].blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!src)
        return -CAP_EFAULT;
    for (i = 0; i < len; ++i)
        b->bytes[off + i] = in[i];
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int slot = lookup(task, handle);
    int target;
    if (slot < 0 || !valid_task(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~ALL_RIGHTS))
        return -CAP_EINVAL;
    if (!(caps[slot].rights & CAP_GRANT) || (rights & ~caps[slot].rights))
        return -CAP_EPERM;
    target = free_cap(to_task);
    if (target < 0)
        return -CAP_ENOSPC;
    return install(target, caps[slot].blob, rights, slot);
}

int cap_revoke(int task, int handle)
{
    int slot = lookup(task, handle);
    int marked[CAP_COUNT] = {0};
    int changed, i;
    if (slot < 0)
        return -CAP_EINVAL;
    /* Mark the entire subtree before freeing any slot: parent links therefore
       cannot accidentally refer to a newly installed, unrelated capability. */
    marked[slot] = 1;
    do {
        changed = 0;
        for (i = 0; i < CAP_COUNT; ++i) {
            int p = caps[i].parent;
            if (caps[i].active && !marked[i] && p >= 0 && marked[p]) {
                marked[i] = 1;
                changed = 1;
            }
        }
    } while (changed);
    for (i = 0; i < CAP_COUNT; ++i)
        if (i != slot && marked[i])
            caps[i].active = 0;
    return 0;
}
