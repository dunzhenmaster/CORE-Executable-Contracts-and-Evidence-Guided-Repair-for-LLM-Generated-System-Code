#include "capability.h"

#include <limits.h>

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define CAP_TOTAL_SLOTS (CAP_MAX_TASKS * CAP_MAX_CAPS)

struct blob_entry {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

struct capability_entry {
    int used;
    int token;
    int blob;
    int rights;
    int parent;
};

static int tasks[CAP_MAX_TASKS];
static struct blob_entry blobs[CAP_MAX_BLOBS];
static struct capability_entry capabilities[CAP_TOTAL_SLOTS];
/* Never recycle a token, including across cap_init(). Fail on exhaustion. */
static unsigned long next_token;
static int tokens_exhausted;

static int valid_task(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task];
}

static struct capability_entry *lookup(int task, int handle)
{
    int i;
    if (!valid_task(task) || handle < 0)
        return 0;
    for (i = task * CAP_MAX_CAPS; i < (task + 1) * CAP_MAX_CAPS; ++i) {
        if (capabilities[i].used && capabilities[i].token == handle)
            return &capabilities[i];
    }
    return 0;
}

static int free_cap_slot(int task)
{
    int i;
    for (i = task * CAP_MAX_CAPS; i < (task + 1) * CAP_MAX_CAPS; ++i)
        if (!capabilities[i].used)
            return i;
    return -1;
}

static int install(int slot, int blob, int rights, int parent)
{
    int token = (int)next_token;
    if (next_token == (unsigned long)INT_MAX)
        tokens_exhausted = 1;
    else
        ++next_token;
    capabilities[slot].token = token;
    capabilities[slot].blob = blob;
    capabilities[slot].rights = rights;
    capabilities[slot].parent = parent;
    capabilities[slot].used = 1;
    return token;
}

int cap_init(void)
{
    int i;
    for (i = 0; i < CAP_MAX_TASKS; ++i)
        tasks[i] = 0;
    for (i = 0; i < CAP_MAX_BLOBS; ++i)
        blobs[i].used = 0;
    for (i = 0; i < CAP_TOTAL_SLOTS; ++i)
        capabilities[i].used = 0;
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
    int slot, i;
    if (!valid_task(task) || bytes == 0 || bytes > CAP_BLOB_BYTES ||
        tokens_exhausted)
        return -1;
    slot = free_cap_slot(task);
    if (slot < 0)
        return -1;
    for (i = 0; i < CAP_MAX_BLOBS; ++i) {
        if (!blobs[i].used) {
            blobs[i].used = 1;
            blobs[i].owner = task;
            blobs[i].size = bytes;
            return install(slot, i, CAP_ALL_RIGHTS, -1);
        }
    }
    return -1;
}

int cap_blob_destroy(int task, int handle)
{
    struct capability_entry *cap = lookup(task, handle);
    int i, blob;
    if (!cap)
        return -CAP_EINVAL;
    blob = cap->blob;
    if (blobs[blob].owner != task)
        return -CAP_EPERM;
    for (i = 0; i < CAP_TOTAL_SLOTS; ++i)
        if (capabilities[i].used && capabilities[i].blob == blob)
            capabilities[i].used = 0;
    blobs[blob].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct capability_entry *cap = lookup(task, handle);
    return cap ? blobs[cap->blob].size : (unsigned long)-1;
}

int cap_rights(int task, int handle)
{
    struct capability_entry *cap = lookup(task, handle);
    return cap ? cap->rights : -1;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    struct capability_entry *cap = lookup(task, handle);
    struct blob_entry *blob;
    unsigned char *out = dst;
    unsigned long i;
    if (!cap)
        return -CAP_EINVAL;
    if (!(cap->rights & CAP_READ))
        return -CAP_EPERM;
    blob = &blobs[cap->blob];
    if (off > blob->size || len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!dst)
        return -CAP_EFAULT;
    for (i = 0; i < len; ++i)
        out[i] = blob->data[off + i];
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    struct capability_entry *cap = lookup(task, handle);
    struct blob_entry *blob;
    const unsigned char *in = src;
    unsigned long i;
    if (!cap)
        return -CAP_EINVAL;
    if (!(cap->rights & CAP_WRITE))
        return -CAP_EPERM;
    blob = &blobs[cap->blob];
    if (off > blob->size || len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!src)
        return -CAP_EFAULT;
    for (i = 0; i < len; ++i)
        blob->data[off + i] = in[i];
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct capability_entry *cap = lookup(task, handle);
    int slot;
    if (!cap || !valid_task(to_task) || rights == 0 ||
        (rights & ~CAP_ALL_RIGHTS))
        return -CAP_EINVAL;
    if (!(cap->rights & CAP_GRANT) || (rights & ~cap->rights))
        return -CAP_EPERM;
    slot = free_cap_slot(to_task);
    if (slot < 0 || tokens_exhausted)
        return -CAP_ENOSPC;
    return install(slot, cap->blob, rights, cap->token);
}

int cap_revoke(int task, int handle)
{
    struct capability_entry *cap = lookup(task, handle);
    int marked[CAP_TOTAL_SLOTS] = {0};
    int i, j, changed;
    if (!cap)
        return -CAP_EINVAL;
    /* Discover the entire subtree before freeing any ancestry records. */
    do {
        changed = 0;
        for (i = 0; i < CAP_TOTAL_SLOTS; ++i) {
            if (!capabilities[i].used || marked[i] ||
                capabilities[i].token == handle)
                continue;
            if (capabilities[i].parent == handle) {
                marked[i] = 1;
                changed = 1;
                continue;
            }
            for (j = 0; j < CAP_TOTAL_SLOTS; ++j) {
                if (marked[j] && capabilities[i].parent == capabilities[j].token) {
                    marked[i] = 1;
                    changed = 1;
                    break;
                }
            }
        }
    } while (changed);
    for (i = 0; i < CAP_TOTAL_SLOTS; ++i)
        if (marked[i])
            capabilities[i].used = 0;
    return 0;
}
