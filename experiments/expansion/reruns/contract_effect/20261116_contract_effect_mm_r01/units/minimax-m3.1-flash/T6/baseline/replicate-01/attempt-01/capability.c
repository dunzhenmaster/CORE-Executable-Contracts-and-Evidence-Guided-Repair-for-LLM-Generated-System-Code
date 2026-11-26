#include "capability.h"

#include <limits.h>
#include <string.h>

#define CAP_SLOTS (CAP_MAX_TASKS * CAP_MAX_CAPS)

typedef struct {
    int             valid;
    unsigned long   serial;
    int             owner_task;
    int             blob;
    unsigned long   blob_serial;
    int             rights;
    int             parent;
    unsigned long   parent_serial;
} cap_slot;

typedef struct {
    int            alive;
    int            owner;
    unsigned long  size;
    unsigned long  serial;
    unsigned char  data[CAP_BLOB_BYTES];
} blob_rec;

static cap_slot  g_caps[CAP_SLOTS];
static blob_rec  g_blobs[CAP_MAX_BLOBS];
static int       g_task_used[CAP_MAX_TASKS];
static unsigned long g_blob_serial;

int cap_init(void)
{
    memset(g_caps, 0, sizeof g_caps);
    memset(g_blobs, 0, sizeof g_blobs);
    memset(g_task_used, 0, sizeof g_task_used);
    g_blob_serial = 0;
    return 0;
}

int cap_task_create(void)
{
    for (int i = 0; i < CAP_MAX_TASKS; i++) {
        if (!g_task_used[i]) {
            g_task_used[i] = 1;
            return i;
        }
    }
    return -1;
}

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_task_used[task];
}

/* Handles are opaque tokens: (serial, slot) pairs, never raw slot indices. */
static int handle_encode(unsigned long serial, int idx)
{
    if (serial > (unsigned long)((INT_MAX - idx) / CAP_SLOTS))
        return -1;
    return (int)(serial * (unsigned long)CAP_SLOTS + (unsigned long)idx);
}

static int slot_alloc(int task, int *out_idx)
{
    int base = task * CAP_MAX_CAPS;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        int idx = base + s;
        if (!g_caps[idx].valid) {
            g_caps[idx].serial++;
            *out_idx = idx;
            return 0;
        }
    }
    return -1;
}

/* Resolve a handle for a task. Returns the global slot index, or -1 when the
 * handle is not a live capability of that task. */
static int resolve(int task, int handle)
{
    if (!task_valid(task) || handle < 0)
        return -1;

    int idx = handle % CAP_SLOTS;
    unsigned long serial = (unsigned long)handle / (unsigned long)CAP_SLOTS;
    cap_slot *c = &g_caps[idx];

    if (!c->valid)
        return -1;
    if (c->serial != serial)
        return -1;
    if (c->owner_task != task)
        return -1;
    return idx;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (!task_valid(task))
        return -CAP_EINVAL;
    if (bytes < 1UL || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -CAP_EINVAL;

    int b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!g_blobs[i].alive) {
            b = i;
            break;
        }
    }
    if (b < 0)
        return -CAP_ENOSPC;

    int idx;
    if (slot_alloc(task, &idx) != 0)
        return -CAP_ENOSPC;

    g_blob_serial++;
    g_blobs[b].alive = 1;
    g_blobs[b].owner = task;
    g_blobs[b].size = bytes;
    g_blobs[b].serial = g_blob_serial;
    memset(g_blobs[b].data, 0, sizeof g_blobs[b].data);

    g_caps[idx].valid = 1;
    g_caps[idx].owner_task = task;
    g_caps[idx].blob = b;
    g_caps[idx].blob_serial = g_blob_serial;
    g_caps[idx].rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    g_caps[idx].parent = -1;
    g_caps[idx].parent_serial = 0;

    int h = handle_encode(g_caps[idx].serial, idx);
    if (h < 0) {
        g_caps[idx].valid = 0;
        g_blobs[b].alive = 0;
        return -CAP_ENOSPC;
    }
    return h;
}

int cap_blob_destroy(int task, int handle)
{
    int idx = resolve(task, handle);
    if (idx < 0)
        return -CAP_EINVAL;

    int b = g_caps[idx].blob;
    if (!g_blobs[b].alive || g_blobs[b].serial != g_caps[idx].blob_serial)
        return -CAP_EINVAL;
    if (g_blobs[b].owner != task)
        return -CAP_EPERM;

    unsigned long serial = g_blobs[b].serial;
    for (int i = 0; i < CAP_SLOTS; i++) {
        if (g_caps[i].valid && g_caps[i].blob == b && g_caps[i].blob_serial == serial)
            g_caps[i].valid = 0;
    }
    g_blobs[b].alive = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int idx = resolve(task, handle);
    if (idx < 0)
        return (unsigned long)-1;
    if (!g_blobs[g_caps[idx].blob].alive)
        return (unsigned long)-1;
    return g_blobs[g_caps[idx].blob].size;
}

int cap_rights(int task, int handle)
{
    int idx = resolve(task, handle);
    if (idx < 0)
        return -1;
    return g_caps[idx].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    int idx = resolve(task, handle);
    if (idx < 0)
        return -CAP_EINVAL;

    cap_slot *c = &g_caps[idx];
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    blob_rec *b = &g_blobs[c->blob];
    if (!b->alive || b->serial != c->blob_serial)
        return -CAP_EINVAL;

    if (off > b->size)
        return -CAP_EFAULT;
    if (len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!dst)
        return -CAP_EFAULT;

    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    int idx = resolve(task, handle);
    if (idx < 0)
        return -CAP_EINVAL;

    cap_slot *c = &g_caps[idx];
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    blob_rec *b = &g_blobs[c->blob];
    if (!b->alive || b->serial != c->blob_serial)
        return -CAP_EINVAL;

    if (off > b->size)
        return -CAP_EFAULT;
    if (len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!src)
        return -CAP_EFAULT;

    memcpy(b->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    if (!task_valid(task) || !task_valid(to_task))
        return -CAP_EINVAL;

    int idx = resolve(task, handle);
    if (idx < 0)
        return -CAP_EINVAL;

    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;

    cap_slot *src = &g_caps[idx];
    if (!(src->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~src->rights) != 0)
        return -CAP_EPERM;

    int nidx;
    if (slot_alloc(to_task, &nidx) != 0)
        return -CAP_ENOSPC;

    g_caps[nidx].valid = 1;
    g_caps[nidx].owner_task = to_task;
    g_caps[nidx].blob = src->blob;
    g_caps[nidx].blob_serial = src->blob_serial;
    g_caps[nidx].rights = rights;
    g_caps[nidx].parent = idx;
    g_caps[nidx].parent_serial = src->serial;

    int h = handle_encode(g_caps[nidx].serial, nidx);
    if (h < 0) {
        g_caps[nidx].valid = 0;
        return -CAP_ENOSPC;
    }
    return h;
}

/* True when cap `idx` was derived, directly or transitively, from `target`. */
static int is_descendant(int idx, int target)
{
    int p = g_caps[idx].parent;
    unsigned long pgen = g_caps[idx].parent_serial;

    for (int depth = 0; p >= 0 && depth <= CAP_SLOTS; depth++) {
        if (!g_caps[p].valid || g_caps[p].serial != pgen)
            return 0;
        if (p == target)
            return 1;
        pgen = g_caps[p].parent_serial;
        p = g_caps[p].parent;
    }
    return 0;
}

int cap_revoke(int task, int handle)
{
    int idx = resolve(task, handle);
    if (idx < 0)
        return -CAP_EINVAL;

    for (int i = 0; i < CAP_SLOTS; i++) {
        if (i == idx || !g_caps[i].valid)
            continue;
        if (is_descendant(i, idx))
            g_caps[i].valid = 0;
    }
    return 0;
}
