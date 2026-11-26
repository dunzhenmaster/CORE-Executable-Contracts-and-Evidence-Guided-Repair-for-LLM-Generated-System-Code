#include "capability.h"

/*
 * Capability-based object manager.
 *
 * Design notes (contract: task-local, opaque, permanently invalid handles):
 *
 * - Every capability ever issued gets a globally unique handle token from a
 *   monotonically increasing counter. Tokens are never reused, so a revoked
 *   or destroyed capability's handle value can never match a live entry
 *   again -- no matter that blob slots or capability slots are later reused.
 * - A capability lives in exactly one task's table. Lookup scans only that
 *   task's table for the token, so a handle passed with a foreign task id is
 *   simply not found (-CAP_EINVAL), even if that task holds its own
 *   capability in the same slot number.
 * - Each capability records the token of the capability it was derived from.
 *   cap_revoke() walks those parent links transitively across all tasks and
 *   drops every descendant; the invoked capability itself survives.
 * - Grant always installs a capability on the same blob as the caller's, so
 *   "all capabilities on blob X" is closed under derivation: destroying a
 *   blob can invalidate them all directly.
 *
 * All bookkeeping lives in these fixed tables; no allocator, no threads,
 * no signals, no atomics.
 */

struct cap_slot {
    int in_use;
    int token;   /* the handle value; globally unique, >= 1, never reused */
    int blob;    /* index into blobs[] */
    int rights;  /* CAP_READ | CAP_WRITE | CAP_GRANT */
    int parent;  /* token of the capability this was derived from; -1 if a root */
};

struct cap_task {
    int in_use;
    struct cap_slot caps[CAP_MAX_CAPS];
};

struct cap_blob {
    int in_use;
    int owner;           /* task id that created the blob */
    unsigned long size;
};

static struct cap_task tasks[CAP_MAX_TASKS];
static struct cap_blob blobs[CAP_MAX_BLOBS];
static unsigned char blob_mem[CAP_MAX_BLOBS][CAP_BLOB_BYTES];
static int next_token = 1;   /* 0 and negatives are never issued as handles */

static int task_ok(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task].in_use;
}

/* The capability designated by (task, handle), or NULL. Handles are tokens
 * valid only inside the given task's own table. */
static struct cap_slot *find_cap(int task, int handle)
{
    if (!task_ok(task) || handle < 0)
        return 0;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        struct cap_slot *s = &tasks[task].caps[i];
        if (s->in_use && s->token == handle)
            return s;
    }
    return 0;
}

/* Drop every capability derived (directly or transitively) from parent_token,
 * across all tasks. Tokens are never reused, so dropped handle values stay
 * dead permanently. */
static void revoke_children(int parent_token)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].in_use)
            continue;
        for (int i = 0; i < CAP_MAX_CAPS; i++) {
            struct cap_slot *s = &tasks[t].caps[i];
            if (s->in_use && s->parent == parent_token) {
                int child = s->token;
                s->in_use = 0;
                revoke_children(child);
            }
        }
    }
}

int cap_init(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        tasks[t].in_use = 0;
        for (int i = 0; i < CAP_MAX_CAPS; i++)
            tasks[t].caps[i].in_use = 0;
    }
    for (int b = 0; b < CAP_MAX_BLOBS; b++) {
        blobs[b].in_use = 0;
        blobs[b].owner = -1;
        blobs[b].size = 0;
        for (int i = 0; i < CAP_BLOB_BYTES; i++)
            blob_mem[b][i] = 0;
    }
    next_token = 1;
    return 0;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].in_use) {
            tasks[t].in_use = 1;
            for (int i = 0; i < CAP_MAX_CAPS; i++)
                tasks[t].caps[i].in_use = 0;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (!task_ok(task))
        return -1;
    if (bytes == 0 || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    /* Validate every resource before mutating anything: no partial state. */
    int bslot = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].in_use) {
            bslot = i;
            break;
        }
    }
    if (bslot < 0)
        return -1;
    int cslot = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!tasks[task].caps[i].in_use) {
            cslot = i;
            break;
        }
    }
    if (cslot < 0)
        return -1;

    blobs[bslot].in_use = 1;
    blobs[bslot].owner = task;
    blobs[bslot].size = bytes;

    struct cap_slot *s = &tasks[task].caps[cslot];
    s->in_use = 1;
    s->token = next_token++;
    s->blob = bslot;
    s->rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    s->parent = -1;
    return s->token;
}

int cap_blob_destroy(int task, int handle)
{
    struct cap_slot *s = find_cap(task, handle);
    if (!s)
        return -CAP_EINVAL;
    if (blobs[s->blob].owner != task)
        return -CAP_EPERM;

    int b = s->blob;
    /* Every capability on this blob, in every task, dies -- including the
     * owner's. Derived capabilities are always on the same blob as their
     * parent, so this set is closed under derivation. Their token values
     * are never reissued, so the old handles stay unusable forever. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].in_use)
            continue;
        for (int i = 0; i < CAP_MAX_CAPS; i++) {
            struct cap_slot *e = &tasks[t].caps[i];
            if (e->in_use && e->blob == b)
                e->in_use = 0;
        }
    }
    blobs[b].in_use = 0;
    blobs[b].owner = -1;
    blobs[b].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct cap_slot *s = find_cap(task, handle);
    if (!s)
        return (unsigned long)-1;
    return blobs[s->blob].size;
}

int cap_rights(int task, int handle)
{
    struct cap_slot *s = find_cap(task, handle);
    if (!s)
        return -1;
    return s->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    struct cap_slot *s = find_cap(task, handle);
    if (!s)
        return -CAP_EINVAL;
    if (!(s->rights & CAP_READ))
        return -CAP_EPERM;

    unsigned long size = blobs[s->blob].size;
    /* off <= size and off + len <= size, without unsigned overflow.
     * Range is checked before the zero-length short circuit. */
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;               /* transfers nothing, pointer not examined */
    if (dst == 0)
        return -CAP_EFAULT;

    unsigned char *d = (unsigned char *)dst;
    for (unsigned long i = 0; i < len; i++)
        d[i] = blob_mem[s->blob][off + i];
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    struct cap_slot *s = find_cap(task, handle);
    if (!s)
        return -CAP_EINVAL;
    if (!(s->rights & CAP_WRITE))
        return -CAP_EPERM;

    unsigned long size = blobs[s->blob].size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;     /* writes nothing */
    if (len == 0)
        return 0;
    if (src == 0)
        return -CAP_EFAULT;

    const unsigned char *p = (const unsigned char *)src;
    for (unsigned long i = 0; i < len; i++)
        blob_mem[s->blob][off + i] = p[i];
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct cap_slot *s = find_cap(task, handle);
    if (!s)
        return -CAP_EINVAL;
    if (!task_ok(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;     /* empty or undefined bits: bad argument */
    if (!(s->rights & CAP_GRANT))
        return -CAP_EPERM;      /* caller may not exercise the grant right */
    if ((rights & ~s->rights) != 0)
        return -CAP_EPERM;      /* may not confer rights the caller lacks */

    /* All checks done before anything is installed: no partial state. */
    int slot = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!tasks[to_task].caps[i].in_use) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -CAP_ENOSPC;

    struct cap_slot *n = &tasks[to_task].caps[slot];
    n->in_use = 1;
    n->token = next_token++;
    n->blob = s->blob;
    n->rights = rights;
    n->parent = s->token;       /* derived from the caller's capability */
    return n->token;            /* the handle belongs to to_task */
}

int cap_revoke(int task, int handle)
{
    struct cap_slot *s = find_cap(task, handle);
    if (!s)
        return -CAP_EINVAL;
    revoke_children(s->token);  /* the invoked capability itself survives */
    return 0;
}
