#include "capability.h"

#include <string.h>

/* All state lives in fixed-size static tables; no allocation, no threads. */

typedef struct {
    int used;
    int handle;   /* globally unique token */
    int blob;     /* index into blobs[] */
    int rights;   /* CAP_READ | CAP_WRITE | CAP_GRANT */
    int parent;   /* handle this capability was derived from, or -1 */
} cap_entry;

typedef struct {
    int used;
    int owner;    /* task that created the blob */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_entry;

static cap_entry caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static blob_entry blobs[CAP_MAX_BLOBS];
static int task_used[CAP_MAX_TASKS];
static int next_handle = 1;

static int valid_task(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && task_used[task];
}

static int alloc_handle(void)
{
    int h = next_handle++;
    if (next_handle <= 0) {
        next_handle = 1; /* wrap guard; practically unreachable */
    }
    return h;
}

static cap_entry *find_cap(int task, int handle)
{
    int i;

    if (!valid_task(task) || handle < 0)
        return NULL;
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (caps[task][i].used && caps[task][i].handle == handle)
            return &caps[task][i];
    }
    return NULL;
}

static int free_slot(int task)
{
    int i;

    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (!caps[task][i].used)
            return i;
    }
    return -1;
}

int cap_init(void)
{
    memset(caps, 0, sizeof(caps));
    memset(blobs, 0, sizeof(blobs));
    memset(task_used, 0, sizeof(task_used));
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_used[t]) {
            task_used[t] = 1;
            memset(caps[t], 0, sizeof(caps[t]));
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int bi = -1;
    int si;
    int h;
    int i;

    if (!valid_task(task))
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].used) {
            bi = i;
            break;
        }
    }
    if (bi < 0)
        return -1;

    si = free_slot(task);
    if (si < 0)
        return -1;

    h = alloc_handle();

    blobs[bi].used = 1;
    blobs[bi].owner = task;
    blobs[bi].size = bytes;
    memset(blobs[bi].data, 0, sizeof(blobs[bi].data));

    caps[task][si].used = 1;
    caps[task][si].handle = h;
    caps[task][si].blob = bi;
    caps[task][si].rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    caps[task][si].parent = -1;

    return h;
}

int cap_blob_destroy(int task, int handle)
{
    cap_entry *cap;
    int bi;
    int t;
    int s;

    cap = find_cap(task, handle);
    if (cap == NULL)
        return -CAP_EINVAL;

    bi = cap->blob;
    if (blobs[bi].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob, in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].used && caps[t][s].blob == bi)
                caps[t][s].used = 0;
        }
    }

    blobs[bi].used = 0;
    blobs[bi].size = 0;

    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_entry *cap = find_cap(task, handle);

    if (cap == NULL)
        return (unsigned long)-1;
    return blobs[cap->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_entry *cap = find_cap(task, handle);

    if (cap == NULL)
        return -1;
    return cap->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    cap_entry *cap;
    blob_entry *blob;

    cap = find_cap(task, handle);
    if (cap == NULL)
        return -CAP_EINVAL;
    if ((cap->rights & CAP_READ) == 0)
        return -CAP_EPERM;

    blob = &blobs[cap->blob];
    if (off > blob->size || len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, blob->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    cap_entry *cap;
    blob_entry *blob;

    cap = find_cap(task, handle);
    if (cap == NULL)
        return -CAP_EINVAL;
    if ((cap->rights & CAP_WRITE) == 0)
        return -CAP_EPERM;

    blob = &blobs[cap->blob];
    if (off > blob->size || len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(blob->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_entry *cap;
    int si;

    if (!valid_task(task) || !valid_task(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;

    cap = find_cap(task, handle);
    if (cap == NULL)
        return -CAP_EINVAL;
    if ((cap->rights & CAP_GRANT) == 0)
        return -CAP_EPERM;
    if ((rights & ~cap->rights) != 0)
        return -CAP_EPERM;

    si = free_slot(to_task);
    if (si < 0)
        return -CAP_ENOSPC;

    caps[to_task][si].used = 1;
    caps[to_task][si].handle = alloc_handle();
    caps[to_task][si].blob = cap->blob;
    caps[to_task][si].rights = rights;
    caps[to_task][si].parent = cap->handle;

    return caps[to_task][si].handle;
}

int cap_revoke(int task, int handle)
{
    cap_entry *cap;
    int stack[CAP_MAX_TASKS * CAP_MAX_CAPS + 1];
    int sp = 0;
    int t;
    int s;

    cap = find_cap(task, handle);
    if (cap == NULL)
        return -CAP_EINVAL;

    stack[sp++] = cap->handle;
    while (sp > 0) {
        int parent = stack[--sp];

        for (t = 0; t < CAP_MAX_TASKS; t++) {
            for (s = 0; s < CAP_MAX_CAPS; s++) {
                cap_entry *c = &caps[t][s];

                if (c->used && c->parent == parent) {
                    c->used = 0;
                    stack[sp++] = c->handle;
                }
            }
        }
    }

    return 0;
}
