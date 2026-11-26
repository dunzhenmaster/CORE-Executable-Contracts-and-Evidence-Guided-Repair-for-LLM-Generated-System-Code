#include "capability.h"

#include <limits.h>
#include <string.h>

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define TOTAL_CAPS (CAP_MAX_TASKS * CAP_MAX_CAPS)

struct blob_entry {
    int active;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

struct capability_entry {
    int active;
    int token;
    int blob;
    int rights;
    int parent;
};

static int tasks[CAP_MAX_TASKS];
static struct blob_entry blobs[CAP_MAX_BLOBS];
static struct capability_entry caps[TOTAL_CAPS];
/* Never recycle tokens, including across cap_init(). Exhaustion is fail-closed. */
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
        if (caps[i].active && caps[i].token == handle)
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

static int fresh_token(void)
{
    int token;
    if (tokens_exhausted)
        return -1;
    token = next_token;
    if (next_token == INT_MAX)
        tokens_exhausted = 1;
    else
        ++next_token;
    return token;
}

int cap_init(void)
{
    int i;
    for (i = 0; i < CAP_MAX_TASKS; ++i)
        tasks[i] = 0;
    for (i = 0; i < CAP_MAX_BLOBS; ++i)
        blobs[i].active = 0;
    for (i = 0; i < TOTAL_CAPS; ++i)
        caps[i].active = 0;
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
    int slot, blob, token;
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
    token = fresh_token();
    if (token < 0)
        return -1;
    blobs[blob].active = 1;
    blobs[blob].owner = task;
    blobs[blob].size = bytes;
    caps[slot].active = 1;
    caps[slot].token = token;
    caps[slot].blob = blob;
    caps[slot].rights = ALL_RIGHTS;
    caps[slot].parent = -1;
    return token;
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
    if (slot < 0)
        return -1;
    return caps[slot].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int slot = find_cap(task, handle);
    struct blob_entry *blob;
    if (slot < 0)
        return -CAP_EINVAL;
    if (!(caps[slot].rights & CAP_READ))
        return -CAP_EPERM;
    blob = &blobs[caps[slot].blob];
    /* Subtraction avoids unsigned overflow in off + len. */
    if (off > blob->size || len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;
    memmove(dst, blob->data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    int slot = find_cap(task, handle);
    struct blob_entry *blob;
    if (slot < 0)
        return -CAP_EINVAL;
    if (!(caps[slot].rights & CAP_WRITE))
        return -CAP_EPERM;
    blob = &blobs[caps[slot].blob];
    if (off > blob->size || len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;
    memmove(blob->data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int parent = find_cap(task, handle);
    int slot, token;
    if (parent < 0 || !valid_task(to_task) || rights == 0 ||
        (rights & ~ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(caps[parent].rights & CAP_GRANT) ||
        (rights & ~caps[parent].rights) != 0)
        return -CAP_EPERM;
    slot = free_cap(to_task);
    if (slot < 0)
        return -CAP_ENOSPC;
    token = fresh_token();
    if (token < 0)
        return -CAP_ENOSPC;
    caps[slot].active = 1;
    caps[slot].token = token;
    caps[slot].blob = caps[parent].blob;
    caps[slot].rights = rights;
    caps[slot].parent = parent;
    return token;
}

int cap_revoke(int task, int handle)
{
    int root = find_cap(task, handle);
    int descendants[TOTAL_CAPS] = {0};
    int changed, i;
    if (root < 0)
        return -CAP_EINVAL;
    /* Compute the complete closure before freeing any slot. A surviving
       capability's parent can therefore never be a recycled slot. */
    do {
        changed = 0;
        for (i = 0; i < TOTAL_CAPS; ++i) {
            int parent;
            if (!caps[i].active || i == root || descendants[i])
                continue;
            parent = caps[i].parent;
            if (parent == root || (parent >= 0 && descendants[parent])) {
                descendants[i] = 1;
                changed = 1;
            }
        }
    } while (changed);
    for (i = 0; i < TOTAL_CAPS; ++i) {
        if (descendants[i])
            caps[i].active = 0;
    }
    return 0;
}
