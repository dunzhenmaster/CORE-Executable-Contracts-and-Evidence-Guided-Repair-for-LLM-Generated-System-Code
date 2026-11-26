/*
 * capability.c -- capability-based object manager (microkernel style).
 *
 * All bookkeeping lives in fixed-size static tables; no allocator, no threads,
 * no signals, no file system access.
 *
 * Handle representation
 * ---------------------
 * A handle is a globally unique, never-reused token (a monotonically increasing
 * counter value), NOT an index and not a per-table slot number.  Each capability
 * slot records the token it was published with.  Looking a handle up means
 * "find the live slot in *this* task's table whose stored token equals the
 * handle".  Consequences:
 *   - a handle obtained by task A is worthless to task B (different tokens),
 *     so cross-task use is a bad handle (-CAP_EINVAL) even though the slot
 *     numbers may coincide;
 *   - invalidating a capability (revoke, or blob destroy) just clears the slot:
 *     the token is gone forever, so the old handle stays unusable even after the
 *     slot (or a later blob slot) is recycled by new creates.
 *
 * Derivation / revocation
 * -----------------------
 * Every capability records the global index of the capability it was derived
 * from (-1 for a root, i.e. the creating task's own capability).  cap_revoke()
 * clears the whole subtree reachable through those parent links: children are
 * found by "whose parent index is the target", transitively.  Because revoking
 * (or destroying a blob) always clears an entire subtree at once, a live
 * capability's parent link can never dangle: every ancestor of a live
 * capability is itself live.  The revoked capability itself survives.
 */

#include "capability.h"

#include <string.h>

#define CAP_TOTAL_SLOTS (CAP_MAX_TASKS * CAP_MAX_CAPS)
#define CAP_ALL_RIGHTS  (CAP_READ | CAP_WRITE | CAP_GRANT)

typedef struct {
    int in_use;
    int blob;    /* index into g_blobs */
    int rights;  /* CAP_READ | CAP_WRITE | CAP_GRANT */
    int parent;  /* global capability-slot index of the parent, or -1 */
    int handle;  /* the published token */
} cap_entry;

typedef struct {
    int in_use;
    int owner;   /* task id of the creating task */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_entry;

static cap_entry  g_caps[CAP_TOTAL_SLOTS];
static blob_entry g_blobs[CAP_MAX_BLOBS];
static int        g_task_live[CAP_MAX_TASKS];
static int        g_next_handle;

/* ------------------------------------------------------------------ helpers */

static int valid_task(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_task_live[task];
}

static int alloc_handle(void)
{
    if (g_next_handle < 1)
        g_next_handle = 1;
    return g_next_handle++;
}

/* Global slot index of the live capability in `task`'s table carrying `handle`,
 * or -1.  Matching on both task and token is what makes a handle task-private. */
static int find_cap(int task, int handle)
{
    int base, i;

    if (!valid_task(task))
        return -1;

    base = task * CAP_MAX_CAPS;
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        int idx = base + i;
        if (g_caps[idx].in_use && g_caps[idx].handle == handle)
            return idx;
    }
    return -1;
}

/* First free capability slot inside `task`'s table, or -1. */
static int free_cap_slot(int task)
{
    int base = task * CAP_MAX_CAPS;
    int i;

    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (!g_caps[base + i].in_use)
            return base + i;
    }
    return -1;
}

static int free_blob_slot(void)
{
    int i;

    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!g_blobs[i].in_use)
            return i;
    }
    return -1;
}

/* Publish a capability for `blob` in slot `idx`.  Returns its handle. */
static int publish_cap(int idx, int blob, int rights, int parent)
{
    g_caps[idx].in_use = 1;
    g_caps[idx].blob = blob;
    g_caps[idx].rights = rights;
    g_caps[idx].parent = parent;
    g_caps[idx].handle = alloc_handle();
    return g_caps[idx].handle;
}

static void drop_cap(int idx)
{
    g_caps[idx].in_use = 0;
    g_caps[idx].parent = -1;
    g_caps[idx].handle = 0;
}

/* Clear every capability derived (directly or transitively) from slot `root`.
 * `root` itself is left untouched. */
static void revoke_subtree(int root)
{
    int doomed[CAP_TOTAL_SLOTS];
    int i, changed;

    for (i = 0; i < CAP_TOTAL_SLOTS; i++)
        doomed[i] = 0;

    /* Least fixpoint: a live cap is doomed if its parent is the root or is
     * itself doomed. */
    do {
        changed = 0;
        for (i = 0; i < CAP_TOTAL_SLOTS; i++) {
            int p;

            if (doomed[i] || i == root || !g_caps[i].in_use)
                continue;

            p = g_caps[i].parent;
            if (p == root || (p >= 0 && p < CAP_TOTAL_SLOTS && doomed[p])) {
                doomed[i] = 1;
                changed = 1;
            }
        }
    } while (changed);

    for (i = 0; i < CAP_TOTAL_SLOTS; i++) {
        if (doomed[i])
            drop_cap(i);
    }
}

/* --------------------------------------------------------------------- API */

int cap_init(void)
{
    int i;

    for (i = 0; i < CAP_TOTAL_SLOTS; i++) {
        g_caps[i].in_use = 0;
        g_caps[i].blob = -1;
        g_caps[i].rights = 0;
        g_caps[i].parent = -1;
        g_caps[i].handle = 0;
    }
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        g_blobs[i].in_use = 0;
        g_blobs[i].owner = -1;
        g_blobs[i].size = 0;
    }
    for (i = 0; i < CAP_MAX_TASKS; i++)
        g_task_live[i] = 0;

    g_next_handle = 1;
    return 0;
}

int cap_task_create(void)
{
    int i;

    for (i = 0; i < CAP_MAX_TASKS; i++) {
        if (!g_task_live[i]) {
            g_task_live[i] = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int bi, ci;

    if (!valid_task(task))
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    bi = free_blob_slot();
    if (bi < 0)
        return -1;
    ci = free_cap_slot(task);
    if (ci < 0)
        return -1;

    g_blobs[bi].in_use = 1;
    g_blobs[bi].owner = task;
    g_blobs[bi].size = bytes;
    memset(g_blobs[bi].data, 0, sizeof(g_blobs[bi].data));

    return publish_cap(ci, bi, CAP_ALL_RIGHTS, -1);
}

int cap_blob_destroy(int task, int handle)
{
    int ci, blob, i;

    ci = find_cap(task, handle);
    if (ci < 0)
        return -CAP_EINVAL;

    blob = g_caps[ci].blob;
    if (blob < 0 || blob >= CAP_MAX_BLOBS || !g_blobs[blob].in_use)
        return -CAP_EINVAL;

    /* Only the owning task may destroy the blob. */
    if (g_blobs[blob].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob, in every task. */
    for (i = 0; i < CAP_TOTAL_SLOTS; i++) {
        if (g_caps[i].in_use && g_caps[i].blob == blob)
            drop_cap(i);
    }

    g_blobs[blob].in_use = 0;
    g_blobs[blob].owner = -1;
    g_blobs[blob].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int ci, blob;

    ci = find_cap(task, handle);
    if (ci < 0)
        return (unsigned long)-1;

    blob = g_caps[ci].blob;
    if (blob < 0 || blob >= CAP_MAX_BLOBS || !g_blobs[blob].in_use)
        return (unsigned long)-1;

    return g_blobs[blob].size;
}

int cap_rights(int task, int handle)
{
    int ci = find_cap(task, handle);

    if (ci < 0)
        return -1;
    return g_caps[ci].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    int ci, blob;
    const unsigned char *base;

    ci = find_cap(task, handle);
    if (ci < 0)
        return -CAP_EINVAL;

    if (!(g_caps[ci].rights & CAP_READ))
        return -CAP_EPERM;

    blob = g_caps[ci].blob;
    if (blob < 0 || blob >= CAP_MAX_BLOBS || !g_blobs[blob].in_use)
        return -CAP_EINVAL;

    if (off > g_blobs[blob].size)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (len > g_blobs[blob].size - off)
        return -CAP_EFAULT;
    if (dst == NULL)
        return -CAP_EFAULT;

    base = g_blobs[blob].data;
    memcpy(dst, base + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    int ci, blob;
    unsigned char *base;

    ci = find_cap(task, handle);
    if (ci < 0)
        return -CAP_EINVAL;

    if (!(g_caps[ci].rights & CAP_WRITE))
        return -CAP_EPERM;

    blob = g_caps[ci].blob;
    if (blob < 0 || blob >= CAP_MAX_BLOBS || !g_blobs[blob].in_use)
        return -CAP_EINVAL;

    if (off > g_blobs[blob].size)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (len > g_blobs[blob].size - off)
        return -CAP_EFAULT;
    if (src == NULL)
        return -CAP_EFAULT;

    base = g_blobs[blob].data;
    memcpy(base + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int ci, ni, h;
    const int arg_mask = CAP_READ | CAP_WRITE | CAP_GRANT;

    ci = find_cap(task, handle);
    if (ci < 0)
        return -CAP_EINVAL;

    if (!valid_task(to_task))
        return -CAP_EINVAL;

    /* The requested rights must be a non-empty subset of the defined rights. */
    if (rights == 0 || (rights & ~arg_mask) != 0)
        return -CAP_EINVAL;

    /* Authority: the caller must be allowed to hand capabilities out. */
    if (!(g_caps[ci].rights & CAP_GRANT))
        return -CAP_EPERM;

    /* No amplification: the derived capability carries at most what the caller
     * holds. */
    if ((rights & ~g_caps[ci].rights) != 0)
        return -CAP_EINVAL;

    ni = free_cap_slot(to_task);
    if (ni < 0)
        return -CAP_ENOSPC;

    h = publish_cap(ni, g_caps[ci].blob, rights, ci);
    return h;
}

int cap_revoke(int task, int handle)
{
    int ci = find_cap(task, handle);

    if (ci < 0)
        return -CAP_EINVAL;

    revoke_subtree(ci);   /* the named capability itself survives */
    return 0;
}
