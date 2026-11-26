#include "capability.h"
#include <limits.h>

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define TOTAL_CAPS (CAP_MAX_TASKS * CAP_MAX_CAPS)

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
static struct capability_entry caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
/* Tokens are globally unique, including across resets. Never wrap or reuse. */
static unsigned long next_token;

static int valid_task(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task];
}

static struct capability_entry *lookup(int task, int handle)
{
    int i;
    if (!valid_task(task) || handle < 0)
        return NULL;
    for (i = 0; i < CAP_MAX_CAPS; ++i) {
        if (caps[task][i].used && caps[task][i].token == handle)
            return &caps[task][i];
    }
    return NULL;
}

static struct capability_entry *free_cap(int task)
{
    int i;
    for (i = 0; i < CAP_MAX_CAPS; ++i) {
        if (!caps[task][i].used)
            return &caps[task][i];
    }
    return NULL;
}

static int new_token(void)
{
    if (next_token > (unsigned long)INT_MAX)
        return -1;
    return (int)next_token++;
}

int cap_init(void)
{
    int task, i;
    for (task = 0; task < CAP_MAX_TASKS; ++task) {
        tasks[task] = 0;
        for (i = 0; i < CAP_MAX_CAPS; ++i)
            caps[task][i].used = 0;
    }
    for (i = 0; i < CAP_MAX_BLOBS; ++i)
        blobs[i].used = 0;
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
    struct capability_entry *entry;
    int i, token;
    if (!valid_task(task) || bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;
    entry = free_cap(task);
    if (entry == NULL)
        return -1;
    for (i = 0; i < CAP_MAX_BLOBS; ++i) {
        if (!blobs[i].used)
            break;
    }
    if (i == CAP_MAX_BLOBS)
        return -1;
    token = new_token();
    if (token < 0)
        return -1;
    blobs[i].used = 1;
    blobs[i].owner = task;
    blobs[i].size = bytes;
    entry->token = token;
    entry->blob = i;
    entry->rights = ALL_RIGHTS;
    entry->parent = -1;
    entry->used = 1;
    return token;
}

int cap_blob_destroy(int task, int handle)
{
    struct capability_entry *entry = lookup(task, handle);
    int blob, t, i;
    if (entry == NULL)
        return -CAP_EINVAL;
    blob = entry->blob;
    if (blobs[blob].owner != task)
        return -CAP_EPERM;
    for (t = 0; t < CAP_MAX_TASKS; ++t) {
        for (i = 0; i < CAP_MAX_CAPS; ++i) {
            if (caps[t][i].used && caps[t][i].blob == blob)
                caps[t][i].used = 0;
        }
    }
    blobs[blob].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct capability_entry *entry = lookup(task, handle);
    return entry == NULL ? (unsigned long)-1 : blobs[entry->blob].size;
}

int cap_rights(int task, int handle)
{
    struct capability_entry *entry = lookup(task, handle);
    return entry == NULL ? -1 : entry->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    struct capability_entry *entry = lookup(task, handle);
    struct blob_entry *blob;
    unsigned char *out = dst;
    unsigned long i;
    if (entry == NULL)
        return -CAP_EINVAL;
    if (!(entry->rights & CAP_READ))
        return -CAP_EPERM;
    blob = &blobs[entry->blob];
    /* Subtraction avoids overflow in off + len. */
    if (off > blob->size || len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;
    for (i = 0; i < len; ++i)
        out[i] = blob->data[off + i];
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    struct capability_entry *entry = lookup(task, handle);
    struct blob_entry *blob;
    const unsigned char *in = src;
    unsigned long i;
    if (entry == NULL)
        return -CAP_EINVAL;
    if (!(entry->rights & CAP_WRITE))
        return -CAP_EPERM;
    blob = &blobs[entry->blob];
    if (off > blob->size || len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;
    for (i = 0; i < len; ++i)
        blob->data[off + i] = in[i];
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct capability_entry *parent = lookup(task, handle);
    struct capability_entry *entry;
    int token;
    if (parent == NULL || !valid_task(to_task) || rights == 0 ||
        (rights & ~ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(parent->rights & CAP_GRANT) || (rights & ~parent->rights) != 0)
        return -CAP_EPERM;
    entry = free_cap(to_task);
    if (entry == NULL)
        return -CAP_ENOSPC;
    token = new_token();
    if (token < 0)
        return -CAP_ENOSPC;
    entry->token = token;
    entry->blob = parent->blob;
    entry->rights = rights;
    entry->parent = parent->token;
    entry->used = 1;
    return token;
}

int cap_revoke(int task, int handle)
{
    int queue[TOTAL_CAPS];
    int first = 0, end = 0, t, i;
    if (lookup(task, handle) == NULL)
        return -CAP_EINVAL;
    queue[end++] = handle;
    /* A capability has one parent, and fresh tokens prevent cycles. The root
       plus its descendants therefore fit in the fixed live-capability bound. */
    while (first < end) {
        int parent = queue[first++];
        for (t = 0; t < CAP_MAX_TASKS; ++t) {
            for (i = 0; i < CAP_MAX_CAPS; ++i) {
                struct capability_entry *entry = &caps[t][i];
                if (entry->used && entry->parent == parent) {
                    queue[end++] = entry->token;
                    entry->used = 0;
                }
            }
        }
    }
    return 0;
}
