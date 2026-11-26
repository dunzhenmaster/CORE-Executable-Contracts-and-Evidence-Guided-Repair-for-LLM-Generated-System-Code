#include "capability.h"
#include <limits.h>

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define TOTAL_CAPS (CAP_MAX_TASKS * CAP_MAX_CAPS)

struct blob_record {
    int live;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

struct cap_record {
    int live;
    int handle;
    int blob;
    int rights;
    int parent;
};

static int tasks[CAP_MAX_TASKS];
static struct blob_record blobs[CAP_MAX_BLOBS];
static struct cap_record caps[TOTAL_CAPS];
/* Tokens are never recycled, including across resets. On token exhaustion,
 * refuse new capabilities rather than allowing an old token to become valid. */
static unsigned int next_handle;
static int handles_exhausted;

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
        if (caps[i].live && caps[i].handle == handle)
            return i;
    }
    return -1;
}

static int free_cap(int task)
{
    int i;
    for (i = task * CAP_MAX_CAPS; i < (task + 1) * CAP_MAX_CAPS; ++i) {
        if (!caps[i].live)
            return i;
    }
    return -1;
}

static int install_cap(int slot, int blob, int rights, int parent)
{
    int handle = (int)next_handle;
    if (next_handle == (unsigned int)INT_MAX)
        handles_exhausted = 1;
    else
        ++next_handle;
    caps[slot].handle = handle;
    caps[slot].blob = blob;
    caps[slot].rights = rights;
    caps[slot].parent = parent;
    caps[slot].live = 1;
    return handle;
}

int cap_init(void)
{
    int i;
    for (i = 0; i < CAP_MAX_TASKS; ++i)
        tasks[i] = 0;
    for (i = 0; i < CAP_MAX_BLOBS; ++i)
        blobs[i].live = 0;
    for (i = 0; i < TOTAL_CAPS; ++i)
        caps[i].live = 0;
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
    int slot, blob;
    if (!valid_task(task) || bytes == 0 || bytes > CAP_BLOB_BYTES ||
        handles_exhausted)
        return -1;
    slot = free_cap(task);
    if (slot < 0)
        return -1;
    for (blob = 0; blob < CAP_MAX_BLOBS; ++blob) {
        if (!blobs[blob].live)
            break;
    }
    if (blob == CAP_MAX_BLOBS)
        return -1;
    blobs[blob].owner = task;
    blobs[blob].size = bytes;
    blobs[blob].live = 1;
    return install_cap(slot, blob, ALL_RIGHTS, -1);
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
        if (caps[i].live && caps[i].blob == blob)
            caps[i].live = 0;
    }
    blobs[blob].live = 0;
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

static int check_access(int task, int handle, unsigned long off,
                        unsigned long len, int right)
{
    int slot = find_cap(task, handle);
    unsigned long size;
    if (slot < 0)
        return -CAP_EINVAL;
    if (!(caps[slot].rights & right))
        return -CAP_EPERM;
    size = blobs[caps[slot].blob].size;
    /* Subtraction avoids overflow in off + len. */
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    return caps[slot].blob;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int blob = check_access(task, handle, off, len, CAP_READ);
    unsigned long i;
    unsigned char *out;
    if (blob < 0)
        return blob;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;
    out = (unsigned char *)dst;
    for (i = 0; i < len; ++i)
        out[i] = blobs[blob].data[off + i];
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    int blob = check_access(task, handle, off, len, CAP_WRITE);
    unsigned long i;
    const unsigned char *in;
    if (blob < 0)
        return blob;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;
    in = (const unsigned char *)src;
    for (i = 0; i < len; ++i)
        blobs[blob].data[off + i] = in[i];
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int slot = find_cap(task, handle);
    int dest;
    if (slot < 0 || !valid_task(to_task) || rights == 0 ||
        (rights & ~ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(caps[slot].rights & CAP_GRANT) ||
        (rights & ~caps[slot].rights) != 0)
        return -CAP_EPERM;
    dest = free_cap(to_task);
    if (dest < 0 || handles_exhausted)
        return -CAP_ENOSPC;
    return install_cap(dest, caps[slot].blob, rights, handle);
}

int cap_revoke(int task, int handle)
{
    int slot = find_cap(task, handle);
    int marked[TOTAL_CAPS] = {0};
    int i, j, changed;
    if (slot < 0)
        return -CAP_EINVAL;
    marked[slot] = 1;
    /* Keep the derivation graph intact until its entire reachable subtree has
     * been identified, independent of slot ordering and same-task grants. */
    do {
        changed = 0;
        for (i = 0; i < TOTAL_CAPS; ++i) {
            if (!caps[i].live || marked[i])
                continue;
            for (j = 0; j < TOTAL_CAPS; ++j) {
                if (marked[j] && caps[i].parent == caps[j].handle) {
                    marked[i] = 1;
                    changed = 1;
                    break;
                }
            }
        }
    } while (changed);
    for (i = 0; i < TOTAL_CAPS; ++i) {
        if (marked[i] && i != slot)
            caps[i].live = 0;
    }
    return 0;
}
