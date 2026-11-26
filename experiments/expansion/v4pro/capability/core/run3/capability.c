/*
 * capability.c - capability-based object manager.
 *
 * Single-file implementation of the interface declared in capability.h.
 *
 * Design notes
 * ------------
 * - Handles are opaque tokens drawn from a module-wide monotonically
 *   increasing counter that is never reused.  A handle is resolved by
 *   scanning the calling task's own capability table for the token, so a
 *   handle is inherently task-local, and a revoked / destroyed /
 *   invalidated handle value can never become valid again, no matter how
 *   blob slots or capability slots are reused afterwards.
 * - Each capability records the token of the capability it was derived
 *   from (0 for root capabilities created by cap_blob_create).  Revocation
 *   walks that derivation forest and invalidates every descendant in every
 *   task, while the revoked capability itself survives.
 * - All bookkeeping lives in fixed tables and static variables owned by
 *   this layer: no system allocator, no threads, no signals, no atomics,
 *   no file I/O.
 */

#include "capability.h"

#include <string.h>

struct cap_entry {
    unsigned long long token;  /* 0 = empty slot; otherwise the opaque handle */
    int blob;                  /* blob table index this capability designates */
    int rights;                /* subset of CAP_READ | CAP_WRITE | CAP_GRANT */
    unsigned long long parent; /* token this capability was derived from; 0 = root */
};

struct blob_entry {
    int used;
    int owner; /* task id that created (and therefore owns) the blob */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static unsigned char task_used[CAP_MAX_TASKS];
static struct blob_entry blobs[CAP_MAX_BLOBS];
static struct cap_entry caps[CAP_MAX_TASKS][CAP_MAX_CAPS];

/* Never reset: keeps issued handle values unique forever (invalidated
 * handles must stay unusable permanently, even across cap_init). */
static unsigned long long next_token;

int cap_init(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        task_used[t] = 0;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            caps[t][s].token = 0;
            caps[t][s].blob = -1;
            caps[t][s].rights = 0;
            caps[t][s].parent = 0;
        }
    }
    for (int b = 0; b < CAP_MAX_BLOBS; b++) {
        blobs[b].used = 0;
        blobs[b].owner = -1;
        blobs[b].size = 0;
    }
    if (next_token == 0)
        next_token = 1;
    return 0;
}

/* Find the slot holding `handle` in task's own capability table, or -1. */
static int find_cap(int task, unsigned long long handle)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task])
        return -1;
    for (int s = 0; s < CAP_MAX_CAPS; s++)
        if (caps[task][s].token == handle)
            return s;
    return -1;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_used[t]) {
            task_used[t] = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task])
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    int bi = -1;
    for (int b = 0; b < CAP_MAX_BLOBS; b++)
        if (!blobs[b].used) {
            bi = b;
            break;
        }
    if (bi < 0)
        return -1;

    int slot = -1;
    for (int s = 0; s < CAP_MAX_CAPS; s++)
        if (caps[task][s].token == 0) {
            slot = s;
            break;
        }
    if (slot < 0)
        return -1;

    /* All checks passed: commit atomically, no partial state. */
    blobs[bi].used = 1;
    blobs[bi].owner = task;
    blobs[bi].size = bytes;
    memset(blobs[bi].data, 0, sizeof(blobs[bi].data));

    caps[task][slot].token = next_token++;
    caps[task][slot].blob = bi;
    caps[task][slot].rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    caps[task][slot].parent = 0;
    return (int)caps[task][slot].token;
}

int cap_blob_destroy(int task, int handle)
{
    int slot = find_cap(task, (unsigned long long)handle);
    if (slot < 0)
        return -CAP_EINVAL;

    int bi = caps[task][slot].blob;
    if (blobs[bi].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob in every task, including
     * the owner's own capabilities. */
    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int s = 0; s < CAP_MAX_CAPS; s++)
            if (caps[t][s].token != 0 && caps[t][s].blob == bi)
                caps[t][s].token = 0;

    blobs[bi].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int slot = find_cap(task, (unsigned long long)handle);
    if (slot < 0)
        return (unsigned long)-1;
    return blobs[caps[task][slot].blob].size;
}

int cap_rights(int task, int handle)
{
    int slot = find_cap(task, (unsigned long long)handle);
    if (slot < 0)
        return -1;
    return caps[task][slot].rights;
}

/* Shared body of cap_read/cap_write; `right` selects the required right. */
static long transfer(int task, int handle, unsigned long off, void *dst,
                     const void *src, unsigned long len, int right)
{
    int slot = find_cap(task, (unsigned long long)handle);
    if (slot < 0)
        return -CAP_EINVAL;
    if (!(caps[task][slot].rights & right))
        return -CAP_EPERM;

    struct blob_entry *b = &blobs[caps[task][slot].blob];

    /* Range check first: off <= size and off + len <= size. */
    if (off > b->size)
        return -CAP_EFAULT;
    if (len > b->size - off)
        return -CAP_EFAULT;

    /* Zero-length transfer: no pointer examination, nothing transferred. */
    if (len == 0)
        return 0;

    if (right == CAP_READ) {
        if (dst == NULL)
            return -CAP_EFAULT;
        memcpy(dst, b->data + off, len);
    } else {
        if (src == NULL)
            return -CAP_EFAULT;
        memcpy(b->data + off, src, len);
    }
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    return transfer(task, handle, off, dst, NULL, len, CAP_READ);
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    return transfer(task, handle, off, NULL, src, len, CAP_WRITE);
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int slot = find_cap(task, (unsigned long long)handle);
    if (slot < 0)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !task_used[to_task])
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;

    if (!(caps[task][slot].rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~caps[task][slot].rights) != 0)
        return -CAP_EPERM;

    int fslot = -1;
    for (int s = 0; s < CAP_MAX_CAPS; s++)
        if (caps[to_task][s].token == 0) {
            fslot = s;
            break;
        }
    if (fslot < 0)
        return -CAP_ENOSPC;

    caps[to_task][fslot].token = next_token++;
    caps[to_task][fslot].blob = caps[task][slot].blob;
    caps[to_task][fslot].rights = rights;
    caps[to_task][fslot].parent = caps[task][slot].token;
    return (int)caps[to_task][fslot].token;
}

/* Invalidate every capability derived (directly or transitively) from the
 * one carrying `parent_token`, in every task. */
static void revoke_descendants(unsigned long long parent_token)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].token != 0 && caps[t][s].parent == parent_token) {
                revoke_descendants(caps[t][s].token);
                caps[t][s].token = 0;
            }
        }
    }
}

int cap_revoke(int task, int handle)
{
    int slot = find_cap(task, (unsigned long long)handle);
    if (slot < 0)
        return -CAP_EINVAL;
    revoke_descendants(caps[task][slot].token);
    return 0;
}
