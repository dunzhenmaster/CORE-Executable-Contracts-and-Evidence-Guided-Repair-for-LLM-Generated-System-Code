#include "capability.h"

/*
 * Fixed-table implementation of the capability manager.
 * No allocator, no threads, no signals: everything lives in statics below.
 */

typedef struct {
    int used;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_t;

typedef struct {
    int used;
    int blob;      /* blob slot index, or -1 */
    int rights;    /* bitmask of CAP_READ/CAP_WRITE/CAP_GRANT */
    int parent;      /* caller capability slot in the granter's task table, or -1 */
    int parent_task; /* task that granted this capability, or -1 */
    int revoked;     /* non-zero once revoked/invalidated */
} cap_t;

typedef struct {
    int used;
    cap_t caps[CAP_MAX_CAPS];
} task_t;

static task_t g_tasks[CAP_MAX_TASKS];
static blob_t g_blobs[CAP_MAX_BLOBS];

/* Handle encoding: a handle is opaque; we keep the slot index itself.
 * Opaqueness is preserved by treating any non-returned value as bad. */

int cap_init(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        g_tasks[t].used = 0;
        for (int c = 0; c < CAP_MAX_CAPS; c++) {
            g_tasks[t].caps[c].used = 0;
            g_tasks[t].caps[c].blob = -1;
            g_tasks[t].caps[c].rights = 0;
            g_tasks[t].caps[c].parent = -1;
            g_tasks[t].caps[c].parent_task = -1;
            g_tasks[t].caps[c].revoked = 0;
        }
    }
    for (int b = 0; b < CAP_MAX_BLOBS; b++) {
        g_blobs[b].used = 0;
        g_blobs[b].size = 0;
    }
    return 0;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].used) {
            g_tasks[t].used = 1;
            for (int c = 0; c < CAP_MAX_CAPS; c++) {
                g_tasks[t].caps[c].used = 0;
                g_tasks[t].caps[c].blob = -1;
                g_tasks[t].caps[c].rights = 0;
                g_tasks[t].caps[c].parent = -1;
                g_tasks[t].caps[c].parent_task = -1;
                g_tasks[t].caps[c].revoked = 0;
            }
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !g_tasks[task].used)
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    int bslot = -1;
    for (int b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!g_blobs[b].used) { bslot = b; break; }
    }
    if (bslot < 0) return -1;

    int cslot = -1;
    for (int c = 0; c < CAP_MAX_CAPS; c++) {
        if (!g_tasks[task].caps[c].used) { cslot = c; break; }
    }
    if (cslot < 0) return -1;

    g_blobs[bslot].used = 1;
    g_blobs[bslot].size = bytes;

    cap_t *cap = &g_tasks[task].caps[cslot];
    cap->used = 1;
    cap->blob = bslot;
    cap->rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    cap->parent = -1;
    cap->parent_task = -1;
    cap->revoked = 0;

    return cslot;
}

int cap_blob_destroy(int task, int handle)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !g_tasks[task].used)
        return -CAP_EINVAL;
    if (handle < 0 || handle >= CAP_MAX_CAPS)
        return -CAP_EINVAL;
    cap_t *cap = &g_tasks[task].caps[handle];
    if (!cap->used || cap->revoked || cap->blob < 0)
        return -CAP_EINVAL;

    /* Only the owning task may destroy its blob. */
    int bslot = cap->blob;
    if (g_blobs[bslot].used == 0)
        return -CAP_EINVAL;
    {
        /* The creator's capability is the one with parent == -1 for this blob
         * in this task; verify ownership: the blob's owner is the task whose
         * root capability designates it. We check that this task holds the
         * root capability. */
        int found_root = 0;
        for (int c = 0; c < CAP_MAX_CAPS; c++) {
            cap_t *cc = &g_tasks[task].caps[c];
            if (cc->used && !cc->revoked && cc->blob == bslot && cc->parent == -1) {
                found_root = 1;
                break;
            }
        }
        if (!found_root) return -CAP_EPERM;
    }

    /* Free the blob and invalidate every capability on it in every task,
     * permanently marking the slots revoked so their handle values can
     * never be reused. */
    g_blobs[bslot].used = 0;
    g_blobs[bslot].size = 0;
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].used) continue;
        for (int c = 0; c < CAP_MAX_CAPS; c++) {
            cap_t *cc = &g_tasks[t].caps[c];
            if (cc->used && cc->blob == bslot) {
                cc->revoked = 1;
                cc->rights = 0;
            }
        }
    }
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !g_tasks[task].used)
        return (unsigned long)-1;
    if (handle < 0 || handle >= CAP_MAX_CAPS)
        return (unsigned long)-1;
    cap_t *cap = &g_tasks[task].caps[handle];
    if (!cap->used || cap->revoked || cap->blob < 0)
        return (unsigned long)-1;
    return g_blobs[cap->blob].size;
}

int cap_rights(int task, int handle)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !g_tasks[task].used)
        return -1;
    if (handle < 0 || handle >= CAP_MAX_CAPS)
        return -1;
    cap_t *cap = &g_tasks[task].caps[handle];
    if (!cap->used || cap->revoked || cap->blob < 0)
        return -1;
    return cap->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !g_tasks[task].used)
        return -CAP_EINVAL;
    if (handle < 0 || handle >= CAP_MAX_CAPS)
        return -CAP_EINVAL;
    cap_t *cap = &g_tasks[task].caps[handle];
    if (!cap->used || cap->revoked || cap->blob < 0)
        return -CAP_EINVAL;
    if (!(cap->rights & CAP_READ))
        return -CAP_EPERM;

    blob_t *blob = &g_blobs[cap->blob];
    if (off > blob->size || len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;

    const unsigned char *s = blob->data + off;
    unsigned char *d = (unsigned char *)dst;
    for (unsigned long i = 0; i < len; i++)
        d[i] = s[i];
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !g_tasks[task].used)
        return -CAP_EINVAL;
    if (handle < 0 || handle >= CAP_MAX_CAPS)
        return -CAP_EINVAL;
    cap_t *cap = &g_tasks[task].caps[handle];
    if (!cap->used || cap->revoked || cap->blob < 0)
        return -CAP_EINVAL;
    if (!(cap->rights & CAP_WRITE))
        return -CAP_EPERM;

    blob_t *blob = &g_blobs[cap->blob];
    if (off > blob->size || len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;

    const unsigned char *s = (const unsigned char *)src;
    unsigned char *d = blob->data + off;
    for (unsigned long i = 0; i < len; i++)
        d[i] = s[i];
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !g_tasks[task].used)
        return -CAP_EINVAL;
    if (handle < 0 || handle >= CAP_MAX_CAPS)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !g_tasks[to_task].used)
        return -CAP_EINVAL;

    cap_t *cap = &g_tasks[task].caps[handle];
    if (!cap->used || cap->revoked || cap->blob < 0)
        return -CAP_EINVAL;

    /* Grant requires the CAP_GRANT right. */
    if (!(cap->rights & CAP_GRANT))
        return -CAP_EPERM;

    /* A grant may not confer rights the caller does not hold: -CAP_EPERM.
     * An empty request or one naming undefined bits is a bad argument:
     * -CAP_EINVAL. */
    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)))
        return -CAP_EINVAL;
    if ((rights & cap->rights) != rights)
        return -CAP_EPERM;

    int cslot = -1;
    for (int c = 0; c < CAP_MAX_CAPS; c++) {
        if (!g_tasks[to_task].caps[c].used) { cslot = c; break; }
    }
    if (cslot < 0) return -CAP_ENOSPC;

    cap_t *ncap = &g_tasks[to_task].caps[cslot];
    ncap->used = 1;
    ncap->blob = cap->blob;
    ncap->rights = rights;
    ncap->parent = handle;
    ncap->parent_task = task;
    ncap->revoked = 0;

    return cslot;
}

/* Recursively revoke every capability derived from (task, handle):
 * the root keeps its own capability alive; every descendant in any
 * task is invalidated, transitively. */
static void revoke_tree(int root_task, int root_handle, int task, int handle)
{
    int b = g_tasks[task].caps[handle].blob;
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].used) continue;
        for (int c = 0; c < CAP_MAX_CAPS; c++) {
            cap_t *cc = &g_tasks[t].caps[c];
            if (!cc->used || cc->revoked) continue;
            if (cc->blob != b) continue;
            if (t == root_task && c == root_handle) continue;
            if (cc->parent_task == task && cc->parent == handle) {
                int slot = c;
                cc->revoked = 1;
                cc->rights = 0;
                revoke_tree(root_task, root_handle, t, slot);
            }
        }
    }
}

int cap_revoke(int task, int handle)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !g_tasks[task].used)
        return -CAP_EINVAL;
    if (handle < 0 || handle >= CAP_MAX_CAPS)
        return -CAP_EINVAL;
    cap_t *cap = &g_tasks[task].caps[handle];
    if (!cap->used || cap->revoked || cap->blob < 0)
        return -CAP_EINVAL;

    revoke_tree(task, handle, task, handle);
    return 0;
}
