#include "capability.h"
#include <limits.h>

#define CAP_COUNT (CAP_MAX_TASKS * CAP_MAX_CAPS)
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
static struct cap_entry caps[CAP_COUNT];
/* Never recycle a token, including across resets. Stop issuing on exhaustion. */
static unsigned long next_token;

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
        if (caps[i].used && caps[i].token == handle)
            return i;
    return -1;
}

static int free_cap(int task)
{
    int i;
    for (i = task * CAP_MAX_CAPS; i < (task + 1) * CAP_MAX_CAPS; ++i)
        if (!caps[i].used)
            return i;
    return -1;
}

static int install(int slot, int blob, int rights, int parent)
{
    int token = (int)next_token++;
    caps[slot].used = 1;
    caps[slot].token = token;
    caps[slot].blob = blob;
    caps[slot].rights = rights;
    caps[slot].parent = parent;
    return token;
}

int cap_init(void)
{
    int i;
    for (i = 0; i < CAP_MAX_TASKS; ++i)
        tasks[i] = 0;
    for (i = 0; i < CAP_MAX_BLOBS; ++i)
        blobs[i] = (struct blob_entry){0};
    for (i = 0; i < CAP_COUNT; ++i)
        caps[i] = (struct cap_entry){0};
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
    if (!valid_task(task) || bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;
    slot = free_cap(task);
    if (slot < 0 || next_token > (unsigned long)INT_MAX)
        return -1;
    for (b = 0; b < CAP_MAX_BLOBS; ++b)
        if (!blobs[b].used)
            break;
    if (b == CAP_MAX_BLOBS)
        return -1;
    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    return install(slot, b, ALL_RIGHTS, -1);
}

int cap_blob_destroy(int task, int handle)
{
    int c = lookup(task, handle);
    int b, i;
    if (c < 0)
        return -CAP_EINVAL;
    b = caps[c].blob;
    if (blobs[b].owner != task)
        return -CAP_EPERM;
    for (i = 0; i < CAP_COUNT; ++i)
        if (caps[i].used && caps[i].blob == b)
            caps[i].used = 0;
    blobs[b].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int c = lookup(task, handle);
    return c < 0 ? (unsigned long)-1 : blobs[caps[c].blob].size;
}

int cap_rights(int task, int handle)
{
    int c = lookup(task, handle);
    return c < 0 ? -1 : caps[c].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int c = lookup(task, handle);
    struct blob_entry *b;
    unsigned long i;
    unsigned char *out = dst;
    if (c < 0)
        return -CAP_EINVAL;
    if (!(caps[c].rights & CAP_READ))
        return -CAP_EPERM;
    b = &blobs[caps[c].blob];
    /* Subtraction after checking off avoids overflow in off + len. */
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;
    for (i = 0; i < len; ++i)
        out[i] = b->data[off + i];
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    int c = lookup(task, handle);
    struct blob_entry *b;
    unsigned long i;
    const unsigned char *in = src;
    if (c < 0)
        return -CAP_EINVAL;
    if (!(caps[c].rights & CAP_WRITE))
        return -CAP_EPERM;
    b = &blobs[caps[c].blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;
    for (i = 0; i < len; ++i)
        b->data[off + i] = in[i];
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int c = lookup(task, handle);
    int slot;
    if (c < 0 || !valid_task(to_task) || rights == 0 ||
        (rights & ~ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(caps[c].rights & CAP_GRANT) || (rights & ~caps[c].rights) != 0)
        return -CAP_EPERM;
    slot = free_cap(to_task);
    if (slot < 0 || next_token > (unsigned long)INT_MAX)
        return -CAP_ENOSPC;
    return install(slot, caps[c].blob, rights, c);
}

int cap_revoke(int task, int handle)
{
    int root = lookup(task, handle);
    int marked[CAP_COUNT] = {0};
    int changed, i;
    if (root < 0)
        return -CAP_EINVAL;
    /* Mark the whole subtree before releasing any slot, preserving ancestry. */
    marked[root] = 1;
    do {
        changed = 0;
        for (i = 0; i < CAP_COUNT; ++i) {
            if (caps[i].used && !marked[i] && caps[i].parent >= 0 &&
                marked[caps[i].parent]) {
                marked[i] = 1;
                changed = 1;
            }
        }
    } while (changed);
    for (i = 0; i < CAP_COUNT; ++i)
        if (i != root && marked[i])
            caps[i].used = 0;
    return 0;
}
