#include "capability.h"

#include <limits.h>
#include <string.h>

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define CAP_TOTAL_SLOTS (CAP_MAX_TASKS * CAP_MAX_CAPS)

struct blob_record {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

struct capability_record {
    int used;
    int handle;
    int blob;
    int rights;
    int parent_handle;
};

static int tasks[CAP_MAX_TASKS];
static struct blob_record blobs[CAP_MAX_BLOBS];
static struct capability_record caps[CAP_MAX_TASKS][CAP_MAX_CAPS];

/* Tokens are unique across tasks and across reuse of any table slot.  Keep
 * this counter across cap_init as well, so reset cannot resurrect a token.
 * When the nonnegative int token space is exhausted, refuse new tokens. */
static unsigned int next_handle;

static int valid_task(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task];
}

static struct capability_record *lookup(int task, int handle)
{
    int i;
    if (!valid_task(task) || handle < 0)
        return NULL;
    for (i = 0; i < CAP_MAX_CAPS; ++i) {
        struct capability_record *c = &caps[task][i];
        if (c->used && c->handle == handle)
            return c;
    }
    return NULL;
}

static int free_cap_slot(int task)
{
    int i;
    for (i = 0; i < CAP_MAX_CAPS; ++i)
        if (!caps[task][i].used)
            return i;
    return -1;
}

static int take_handle(void)
{
    if (next_handle > (unsigned int)INT_MAX)
        return -1;
    return (int)next_handle++;
}

int cap_init(void)
{
    memset(tasks, 0, sizeof tasks);
    memset(blobs, 0, sizeof blobs);
    memset(caps, 0, sizeof caps);
    return 0;
}

int cap_task_create(void)
{
    int task;
    for (task = 0; task < CAP_MAX_TASKS; ++task) {
        if (!tasks[task]) {
            tasks[task] = 1;
            return task;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int slot, blob, handle;
    struct capability_record *c;
    struct blob_record *b;

    if (!valid_task(task) || bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;
    slot = free_cap_slot(task);
    if (slot < 0)
        return -1;
    for (blob = 0; blob < CAP_MAX_BLOBS; ++blob)
        if (!blobs[blob].used)
            break;
    if (blob == CAP_MAX_BLOBS)
        return -1;
    handle = take_handle();
    if (handle < 0)
        return -1;

    b = &blobs[blob];
    memset(b, 0, sizeof *b);
    b->used = 1;
    b->owner = task;
    b->size = bytes;
    c = &caps[task][slot];
    c->used = 1;
    c->handle = handle;
    c->blob = blob;
    c->rights = CAP_ALL_RIGHTS;
    c->parent_handle = -1;
    return handle;
}

int cap_blob_destroy(int task, int handle)
{
    struct capability_record *c = lookup(task, handle);
    int blob, t, slot;
    if (c == NULL)
        return -CAP_EINVAL;
    blob = c->blob;
    if (blobs[blob].owner != task)
        return -CAP_EPERM;

    for (t = 0; t < CAP_MAX_TASKS; ++t) {
        for (slot = 0; slot < CAP_MAX_CAPS; ++slot) {
            struct capability_record *other = &caps[t][slot];
            if (other->used && other->blob == blob)
                memset(other, 0, sizeof *other);
        }
    }
    memset(&blobs[blob], 0, sizeof blobs[blob]);
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct capability_record *c = lookup(task, handle);
    if (c == NULL)
        return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    struct capability_record *c = lookup(task, handle);
    if (c == NULL)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    struct capability_record *c = lookup(task, handle);
    struct blob_record *b;
    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;
    memmove(dst, b->data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    struct capability_record *c = lookup(task, handle);
    struct blob_record *b;
    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;
    memmove(b->data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct capability_record *source, *dest;
    int slot, new_handle;

    if (!valid_task(to_task) || rights == 0 || (rights & ~CAP_ALL_RIGHTS))
        return -CAP_EINVAL;
    source = lookup(task, handle);
    if (source == NULL)
        return -CAP_EINVAL;
    if (!(source->rights & CAP_GRANT) || (rights & source->rights) != rights)
        return -CAP_EPERM;
    slot = free_cap_slot(to_task);
    if (slot < 0)
        return -CAP_ENOSPC;
    new_handle = take_handle();
    if (new_handle < 0)
        return -CAP_ENOSPC;

    dest = &caps[to_task][slot];
    dest->used = 1;
    dest->handle = new_handle;
    dest->blob = source->blob;
    dest->rights = rights;
    dest->parent_handle = source->handle;
    return new_handle;
}

int cap_revoke(int task, int handle)
{
    struct capability_record *root = lookup(task, handle);
    int queue[CAP_TOTAL_SLOTS];
    int head = 0, tail = 0;
    int t, slot;
    if (root == NULL)
        return -CAP_EINVAL;

    /* A capability has one parent, and newly allocated tokens cannot form a
     * cycle.  Queue each descendant before clearing its slot.  At most all
     * slots are queued, including the surviving root. */
    queue[tail++] = root->handle;
    while (head < tail) {
        int parent = queue[head++];
        for (t = 0; t < CAP_MAX_TASKS; ++t) {
            for (slot = 0; slot < CAP_MAX_CAPS; ++slot) {
                struct capability_record *c = &caps[t][slot];
                if (c->used && c->parent_handle == parent) {
                    queue[tail++] = c->handle;
                    memset(c, 0, sizeof *c);
                }
            }
        }
    }
    return 0;
}
