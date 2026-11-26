#include "capability.h"

#include <string.h>

/*
 * Handles are tokens, never slot indices: every capability gets a globally
 * unique handle value at creation time, so a handle can never be confused with
 * a different capability that happens to sit in the same slot, and an
 * invalidated handle can never be resurrected by a later reuse of that slot.
 */

#define CAP_NO_PARENT (-1)
#define CAP_HANDLE_LIMIT 0x3FFFFFFEUL

typedef struct {
    int used;
    int blob;
    int rights;
    int handle;
    int parent_handle;
} cap_slot;

typedef struct {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_slot;

static blob_slot g_blobs[CAP_MAX_BLOBS];
static cap_slot g_caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static int g_task_used[CAP_MAX_TASKS];
static unsigned long g_next_handle = 1;

static int alloc_handle(void)
{
    unsigned long h = g_next_handle;

    g_next_handle++;
    if (g_next_handle > CAP_HANDLE_LIMIT)
        g_next_handle = 1;
    return (int)h;
}

static int find_cap_slot(int task, int handle)
{
    int i;

    if (task < 0 || task >= CAP_MAX_TASKS || !g_task_used[task])
        return -1;
    if (handle < 0)
        return -1;
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (g_caps[task][i].used && g_caps[task][i].handle == handle)
            return i;
    }
    return -1;
}

static int free_cap_slot(int task)
{
    int i;

    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (!g_caps[task][i].used)
            return i;
    }
    return -1;
}

/* Free every capability derived (directly or transitively) from the given one. */
static void revoke_derived(int task, int slot)
{
    int parent_handle = g_caps[task][slot].handle;
    int t, s;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (!g_caps[t][s].used)
                continue;
            if (g_caps[t][s].parent_handle != parent_handle)
                continue;
            revoke_derived(t, s);
            g_caps[t][s].used = 0;
        }
    }
}

/* Invalidate every capability designating the given blob, in every task. */
static void invalidate_blob_caps(int blob)
{
    int t, s;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (!g_caps[t][s].used)
                continue;
            if (g_caps[t][s].blob != blob)
                continue;
            revoke_derived(t, s);
            g_caps[t][s].used = 0;
        }
    }
}

int cap_init(void)
{
    memset(g_blobs, 0, sizeof g_blobs);
    memset(g_caps, 0, sizeof g_caps);
    memset(g_task_used, 0, sizeof g_task_used);
    g_next_handle = 1;
    return 0;
}

int cap_task_create(void)
{
    int i;

    for (i = 0; i < CAP_MAX_TASKS; i++) {
        if (!g_task_used[i]) {
            g_task_used[i] = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int blob = -1;
    int slot;
    int handle;
    int i;

    if (task < 0 || task >= CAP_MAX_TASKS || !g_task_used[task])
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!g_blobs[i].used) {
            blob = i;
            break;
        }
    }
    if (blob < 0)
        return -1;

    slot = free_cap_slot(task);
    if (slot < 0)
        return -1;

    handle = alloc_handle();

    g_blobs[blob].used = 1;
    g_blobs[blob].owner = task;
    g_blobs[blob].size = bytes;
    memset(g_blobs[blob].data, 0, bytes);

    g_caps[task][slot].used = 1;
    g_caps[task][slot].blob = blob;
    g_caps[task][slot].rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    g_caps[task][slot].handle = handle;
    g_caps[task][slot].parent_handle = CAP_NO_PARENT;

    return handle;
}

int cap_blob_destroy(int task, int handle)
{
    int slot = find_cap_slot(task, handle);
    int blob;

    if (slot < 0)
        return -CAP_EINVAL;

    blob = g_caps[task][slot].blob;
    if (g_blobs[blob].owner != task)
        return -CAP_EPERM;

    invalidate_blob_caps(blob);
    g_blobs[blob].used = 0;
    g_blobs[blob].owner = -1;
    g_blobs[blob].size = 0;

    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int slot = find_cap_slot(task, handle);

    if (slot < 0)
        return (unsigned long)-1;
    return g_blobs[g_caps[task][slot].blob].size;
}

int cap_rights(int task, int handle)
{
    int slot = find_cap_slot(task, handle);

    if (slot < 0)
        return -1;
    return g_caps[task][slot].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    int slot = find_cap_slot(task, handle);
    blob_slot *b;

    if (slot < 0)
        return -CAP_EINVAL;
    if (!(g_caps[task][slot].rights & CAP_READ))
        return -CAP_EPERM;

    b = &g_blobs[g_caps[task][slot].blob];
    if (off > b->size)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (off + len > b->size)
        return -CAP_EFAULT;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    int slot = find_cap_slot(task, handle);
    blob_slot *b;

    if (slot < 0)
        return -CAP_EINVAL;
    if (!(g_caps[task][slot].rights & CAP_WRITE))
        return -CAP_EPERM;

    b = &g_blobs[g_caps[task][slot].blob];
    if (off > b->size)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (off + len > b->size)
        return -CAP_EFAULT;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(b->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int slot = find_cap_slot(task, handle);
    int dst;
    int parent_handle;
    int new_handle;

    if (slot < 0)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !g_task_used[to_task])
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;

    if (!(g_caps[task][slot].rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~g_caps[task][slot].rights) != 0)
        return -CAP_EPERM;

    dst = free_cap_slot(to_task);
    if (dst < 0)
        return -CAP_ENOSPC;

    parent_handle = g_caps[task][slot].handle;
    new_handle = alloc_handle();

    g_caps[to_task][dst].used = 1;
    g_caps[to_task][dst].blob = g_caps[task][slot].blob;
    g_caps[to_task][dst].rights = rights;
    g_caps[to_task][dst].handle = new_handle;
    g_caps[to_task][dst].parent_handle = parent_handle;

    return new_handle;
}

int cap_revoke(int task, int handle)
{
    int slot = find_cap_slot(task, handle);

    if (slot < 0)
        return -CAP_EINVAL;

    revoke_derived(task, slot);
    return 0;
}
