#include "capability.h"

#include <string.h>

#define CAP_TOTAL (CAP_MAX_TASKS * CAP_MAX_CAPS)

typedef struct {
    int active;
    int blob;
    int rights;
    int owner;
    int slot;
    int parent;          /* index of the capability this was derived from, or -1 */
    unsigned long serial; /* unique across allocations; makes handles opaque */
} cap_entry;

typedef struct {
    int alive;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_entry;

static cap_entry g_caps[CAP_TOTAL];
static blob_entry g_blobs[CAP_MAX_BLOBS];
static int g_task_caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static int g_task_alive[CAP_MAX_TASKS];
static unsigned long g_next_serial = 1;

static int valid_task(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_task_alive[task];
}

static void release_cap(int ci)
{
    cap_entry *e = &g_caps[ci];

    if (e->owner >= 0 && e->owner < CAP_MAX_TASKS &&
        e->slot >= 0 && e->slot < CAP_MAX_CAPS &&
        g_task_caps[e->owner][e->slot] == ci) {
        g_task_caps[e->owner][e->slot] = -1;
    }
    e->active = 0;
}

/*
 * A handle encodes the owning task, the slot, and a serial number. Resolving a
 * handle with any task other than its owner fails, and a stale handle fails
 * once its slot is reused (the stored serial no longer matches).
 */
static int resolve(int task, int handle)
{
    int htask, hslot, ci;
    cap_entry *e;

    if (handle < 0 || !valid_task(task))
        return -1;

    htask = (handle >> 3) & 7;
    hslot = handle & 7;
    if (htask != task || hslot >= CAP_MAX_CAPS)
        return -1;

    ci = g_task_caps[task][hslot];
    if (ci < 0)
        return -1;

    e = &g_caps[ci];
    if (!e->active || e->owner != task || e->slot != hslot)
        return -1;
    if (e->serial != ((unsigned long)handle >> 6))
        return -1;
    if (e->blob < 0 || e->blob >= CAP_MAX_BLOBS || !g_blobs[e->blob].alive)
        return -1;

    return ci;
}

static int alloc_cap_entry(void)
{
    int i;

    for (i = 0; i < CAP_TOTAL; i++) {
        if (!g_caps[i].active)
            return i;
    }
    return -1;
}

static int new_cap(int task, int slot, int blob, int rights, int parent)
{
    int ci = alloc_cap_entry();
    cap_entry *e;
    unsigned long s;

    if (ci < 0)
        return -1;

    s = g_next_serial++;
    if (g_next_serial > 0xFFFFFFUL || g_next_serial == 0)
        g_next_serial = 1;

    e = &g_caps[ci];
    e->active = 1;
    e->blob = blob;
    e->rights = rights;
    e->owner = task;
    e->slot = slot;
    e->parent = parent;
    e->serial = s;

    g_task_caps[task][slot] = ci;
    return ci;
}

static int cap_handle(int ci)
{
    cap_entry *e = &g_caps[ci];

    return (int)((e->serial << 6) |
                 ((unsigned long)e->owner << 3) |
                 (unsigned long)e->slot);
}

int cap_init(void)
{
    int i, j;

    for (i = 0; i < CAP_MAX_TASKS; i++) {
        g_task_alive[i] = 0;
        for (j = 0; j < CAP_MAX_CAPS; j++)
            g_task_caps[i][j] = -1;
    }
    for (i = 0; i < CAP_TOTAL; i++) {
        g_caps[i].active = 0;
        g_caps[i].blob = -1;
        g_caps[i].rights = 0;
        g_caps[i].owner = -1;
        g_caps[i].slot = -1;
        g_caps[i].parent = -1;
        g_caps[i].serial = 0;
    }
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        g_blobs[i].alive = 0;
        g_blobs[i].owner = -1;
        g_blobs[i].size = 0;
    }
    /* The serial counter is deliberately not rewound, so handles from before
     * cap_init() cannot happen to validate after it. */

    return 0;
}

int cap_task_create(void)
{
    int i;

    for (i = 0; i < CAP_MAX_TASKS; i++) {
        if (!g_task_alive[i]) {
            g_task_alive[i] = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int bi, slot, ci;

    if (!valid_task(task))
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (bi = 0; bi < CAP_MAX_BLOBS; bi++) {
        if (!g_blobs[bi].alive)
            break;
    }
    if (bi == CAP_MAX_BLOBS)
        return -1;

    for (slot = 0; slot < CAP_MAX_CAPS; slot++) {
        if (g_task_caps[task][slot] < 0)
            break;
    }
    if (slot == CAP_MAX_CAPS)
        return -1;

    g_blobs[bi].alive = 1;
    g_blobs[bi].owner = task;
    g_blobs[bi].size = bytes;

    ci = new_cap(task, slot, bi, CAP_READ | CAP_WRITE | CAP_GRANT, -1);
    if (ci < 0) {
        g_blobs[bi].alive = 0;
        g_blobs[bi].owner = -1;
        g_blobs[bi].size = 0;
        return -1;
    }

    return cap_handle(ci);
}

int cap_blob_destroy(int task, int handle)
{
    int ci = resolve(task, handle);
    int bi, i;

    if (ci < 0)
        return -CAP_EINVAL;

    bi = g_caps[ci].blob;
    if (g_blobs[bi].owner != task)
        return -CAP_EPERM;

    for (i = 0; i < CAP_TOTAL; i++) {
        if (g_caps[i].active && g_caps[i].blob == bi)
            release_cap(i);
    }

    g_blobs[bi].alive = 0;
    g_blobs[bi].owner = -1;
    g_blobs[bi].size = 0;

    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int ci = resolve(task, handle);

    if (ci < 0)
        return (unsigned long)-1;

    return g_blobs[g_caps[ci].blob].size;
}

int cap_rights(int task, int handle)
{
    int ci = resolve(task, handle);

    if (ci < 0)
        return -1;

    return g_caps[ci].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int ci = resolve(task, handle);
    cap_entry *e;
    unsigned long size;
    blob_entry *b;

    if (ci < 0)
        return -CAP_EINVAL;

    e = &g_caps[ci];
    if (!(e->rights & CAP_READ))
        return -CAP_EPERM;

    b = &g_blobs[e->blob];
    size = b->size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    int ci = resolve(task, handle);
    cap_entry *e;
    unsigned long size;
    blob_entry *b;

    if (ci < 0)
        return -CAP_EINVAL;

    e = &g_caps[ci];
    if (!(e->rights & CAP_WRITE))
        return -CAP_EPERM;

    b = &g_blobs[e->blob];
    size = b->size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(b->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int ci = resolve(task, handle);
    cap_entry *e;
    int slot, nci;

    if (ci < 0)
        return -CAP_EINVAL;

    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;

    e = &g_caps[ci];
    if (!(e->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~e->rights) != 0)
        return -CAP_EPERM;

    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !g_task_alive[to_task])
        return -CAP_EINVAL;

    for (slot = 0; slot < CAP_MAX_CAPS; slot++) {
        if (g_task_caps[to_task][slot] < 0)
            break;
    }
    if (slot == CAP_MAX_CAPS)
        return -CAP_ENOSPC;

    nci = new_cap(to_task, slot, e->blob, rights, ci);
    if (nci < 0)
        return -CAP_ENOSPC;

    return cap_handle(nci);
}

int cap_revoke(int task, int handle)
{
    int ci = resolve(task, handle);
    int stack[CAP_TOTAL];
    int sp = 0;

    if (ci < 0)
        return -CAP_EINVAL;

    stack[sp++] = ci;
    while (sp > 0) {
        int parent = stack[--sp];
        int i;

        for (i = 0; i < CAP_TOTAL; i++) {
            if (g_caps[i].active && g_caps[i].parent == parent) {
                stack[sp++] = i;
                release_cap(i);
            }
        }
    }

    return 0;
}
