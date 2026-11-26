#include "capability.h"

#include <string.h>

#define CAP_ENTRY_COUNT (CAP_MAX_TASKS * CAP_MAX_CAPS)
#define CAP_HANDLE_SLOT_MASK 63UL

typedef struct {
    int in_use;
    int task;
    int blob;
    int rights;
    int parent;
    unsigned long gen;
} cap_slot_t;

typedef struct {
    int alive;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_rec_t;

static blob_rec_t g_blobs[CAP_MAX_BLOBS];
static cap_slot_t g_caps[CAP_ENTRY_COUNT];
static int g_tasks[CAP_MAX_TASKS];

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_tasks[task];
}

static int entry_index(int task, int slot)
{
    return task * CAP_MAX_CAPS + slot;
}

static int find_free_slot(int task)
{
    int s;

    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_caps[entry_index(task, s)].in_use)
            return entry_index(task, s);
    }
    return -1;
}

static int make_handle(int idx)
{
    unsigned long g = g_caps[idx].gen;

    if (g == 0 || g > 0x01FFFFFFUL) {
        g = 1;
        g_caps[idx].gen = 1;
    }
    return (int)((g << 6) | (unsigned long)idx);
}

static cap_slot_t *lookup(int task, int handle)
{
    unsigned long h;
    unsigned long gen;
    int idx;
    cap_slot_t *c;

    if (!task_valid(task) || handle < 0)
        return NULL;

    h = (unsigned long)handle;
    idx = (int)(h & CAP_HANDLE_SLOT_MASK);
    gen = h >> 6;
    if (idx >= CAP_ENTRY_COUNT)
        return NULL;

    c = &g_caps[idx];
    if (!c->in_use || c->gen != gen || c->task != task)
        return NULL;
    return c;
}

static void free_entry(int idx)
{
    g_caps[idx].in_use = 0;
    g_caps[idx].task = -1;
    g_caps[idx].blob = -1;
    g_caps[idx].rights = 0;
    g_caps[idx].parent = -1;
}

static void revoke_children(int idx)
{
    int i;

    for (i = 0; i < CAP_ENTRY_COUNT; i++) {
        if (g_caps[i].in_use && g_caps[i].parent == idx) {
            revoke_children(i);
            free_entry(i);
        }
    }
}

int cap_init(void)
{
    int i;

    for (i = 0; i < CAP_MAX_TASKS; i++)
        g_tasks[i] = 0;

    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        g_blobs[i].alive = 0;
        g_blobs[i].owner = -1;
        g_blobs[i].size = 0;
        memset(g_blobs[i].data, 0, sizeof g_blobs[i].data);
    }

    for (i = 0; i < CAP_ENTRY_COUNT; i++) {
        free_entry(i);
        g_caps[i].gen = 0;
    }
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t]) {
            g_tasks[t] = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int bi = -1;
    int idx;
    int i;

    if (!task_valid(task))
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!g_blobs[i].alive) {
            bi = i;
            break;
        }
    }
    if (bi < 0)
        return -1;

    idx = find_free_slot(task);
    if (idx < 0)
        return -1;

    g_blobs[bi].alive = 1;
    g_blobs[bi].owner = task;
    g_blobs[bi].size = bytes;
    memset(g_blobs[bi].data, 0, (size_t)bytes);

    g_caps[idx].in_use = 1;
    g_caps[idx].task = task;
    g_caps[idx].blob = bi;
    g_caps[idx].rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    g_caps[idx].parent = -1;
    g_caps[idx].gen++;

    return make_handle(idx);
}

int cap_blob_destroy(int task, int handle)
{
    cap_slot_t *c = lookup(task, handle);
    int bi;
    int i;

    if (!c)
        return -CAP_EINVAL;

    bi = c->blob;
    if (g_blobs[bi].owner != task)
        return -CAP_EPERM;

    for (i = 0; i < CAP_ENTRY_COUNT; i++) {
        if (g_caps[i].in_use && g_caps[i].blob == bi)
            free_entry(i);
    }
    g_blobs[bi].alive = 0;
    g_blobs[bi].owner = -1;
    g_blobs[bi].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_slot_t *c = lookup(task, handle);

    if (!c)
        return (unsigned long)-1;
    return g_blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_slot_t *c = lookup(task, handle);

    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    cap_slot_t *c = lookup(task, handle);
    unsigned long size;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    size = g_blobs[c->blob].size;
    if (off > size)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (len > size - off)
        return -CAP_EFAULT;
    if (!dst)
        return -CAP_EFAULT;

    memcpy(dst, g_blobs[c->blob].data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    cap_slot_t *c = lookup(task, handle);
    unsigned long size;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    size = g_blobs[c->blob].size;
    if (off > size)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (len > size - off)
        return -CAP_EFAULT;
    if (!src)
        return -CAP_EFAULT;

    memcpy(g_blobs[c->blob].data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_slot_t *c;
    cap_slot_t *n;
    int idx;
    int blob;

    if (!task_valid(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)))
        return -CAP_EINVAL;

    c = lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & c->rights) != rights)
        return -CAP_EPERM;

    idx = find_free_slot(to_task);
    if (idx < 0)
        return -CAP_ENOSPC;

    blob = c->blob;
    n = &g_caps[idx];
    n->in_use = 1;
    n->task = to_task;
    n->blob = blob;
    n->rights = rights;
    n->parent = (int)(c - g_caps);
    n->gen++;

    return make_handle(idx);
}

int cap_revoke(int task, int handle)
{
    cap_slot_t *c = lookup(task, handle);

    if (!c)
        return -CAP_EINVAL;

    revoke_children((int)(c - g_caps));
    return 0;
}
