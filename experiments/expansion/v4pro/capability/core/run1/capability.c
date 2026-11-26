/*
 * capability.c -- capability-based object manager.
 *
 * Contract-driven implementation (see contract.md):
 *  - Tasks are principals; blobs are byte buffers owned by their creator.
 *  - Handles are opaque, task-local, never-reused tokens (monotonic serials).
 *  - Derivation is tracked by a unique internal id per capability.
 *  - Invalidation is permanent: dead handles can never become valid again,
 *    even when blob slots or capability slots are reused.
 *
 * All bookkeeping lives in fixed tables / static state owned by this module.
 * No system allocator, threads, signals, atomics or file I/O.
 */
#include "capability.h"
#include <string.h>

#define ALL_RIGHTS  (CAP_READ | CAP_WRITE | CAP_GRANT)
#define RIGHTS_MASK (CAP_READ | CAP_WRITE | CAP_GRANT)

struct cap {
    int alive;        /* 1 while this slot holds a usable capability */
    int handle;       /* opaque token handed to the owning task */
    int uid;          /* unique internal id: derivation identity */
    int parent;       /* uid this cap derives from, -1 for roots */
    int blob;         /* blob slot index this cap designates */
    unsigned int gen; /* blob-slot generation at install time */
    int rights;       /* CAP_* bitmask */
};

struct blob {
    int alive;
    int owner;          /* owning task id */
    unsigned long size; /* usable bytes */
    unsigned int gen;   /* bumped whenever the slot is reused */
    unsigned char data[CAP_BLOB_BYTES];
};

static struct cap  caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static struct blob blobs[CAP_MAX_BLOBS];
static int task_alive[CAP_MAX_TASKS];

static int next_handle; /* never reused while the world is up */
static int next_uid;    /* never reused while the world is up */

int cap_init(void) {
    int t, s;
    memset(caps, 0, sizeof(caps));
    memset(blobs, 0, sizeof(blobs));
    memset(task_alive, 0, sizeof(task_alive));
    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            caps[t][s].handle = -1;
            caps[t][s].uid = -1;
            caps[t][s].parent = -1;
            caps[t][s].blob = -1;
        }
    next_handle = 0;
    next_uid = 0;
    return 0;
}

static int task_valid(int t) {
    return t >= 0 && t < CAP_MAX_TASKS && task_alive[t];
}

/* Resolve (task, handle) to a live capability, or NULL.
 * Handles are unique tokens: a value issued to one task never appears in
 * another task's table, so cross-task use fails here. */
static struct cap *find_cap(int task, int handle) {
    int s;
    struct cap *c;
    if (!task_valid(task))
        return NULL;
    for (s = 0; s < CAP_MAX_CAPS; s++) {
        c = &caps[task][s];
        if (c->alive && c->handle == handle) {
            if (c->blob >= 0 && c->blob < CAP_MAX_BLOBS &&
                blobs[c->blob].alive && blobs[c->blob].gen == c->gen)
                return c;
            return NULL; /* stale record: treat the token as dead */
        }
    }
    return NULL;
}

/* Find a capability record by unique internal id, alive or not.
 * Dead records keep their uid until their slot is overwritten, which is what
 * lets the revoke walk follow chains through already-killed ancestors. */
static struct cap *find_by_uid(int uid) {
    int t, s;
    struct cap *c;
    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            c = &caps[t][s];
            if (c->uid == uid)
                return c;
        }
    return NULL;
}

int cap_task_create(void) {
    int t;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_alive[t]) {
            task_alive[t] = 1;
            memset(caps[t], 0, sizeof(caps[t]));
            for (int s = 0; s < CAP_MAX_CAPS; s++) {
                caps[t][s].handle = -1;
                caps[t][s].uid = -1;
                caps[t][s].parent = -1;
                caps[t][s].blob = -1;
            }
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes) {
    int b, s;
    struct cap *c;

    if (!task_valid(task))
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;
    for (b = 0; b < CAP_MAX_BLOBS; b++)
        if (!blobs[b].alive)
            break;
    if (b == CAP_MAX_BLOBS)
        return -1;
    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (!caps[task][s].alive)
            break;
    if (s == CAP_MAX_CAPS)
        return -1;

    /* Both slots are secured: commit atomically (no partial state). */
    blobs[b].alive = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    blobs[b].gen++;
    memset(blobs[b].data, 0, sizeof(blobs[b].data));

    c = &caps[task][s];
    c->alive = 1;
    c->handle = next_handle++;
    c->uid = next_uid++;
    c->parent = -1;
    c->blob = b;
    c->gen = blobs[b].gen;
    c->rights = ALL_RIGHTS;
    return c->handle;
}

int cap_blob_destroy(int task, int handle) {
    struct cap *c = find_cap(task, handle);
    int t, s, b;

    if (!c)
        return -CAP_EINVAL;
    b = c->blob;
    if (blobs[b].owner != task)
        return -CAP_EPERM; /* only the owner may destroy, whatever the rights */

    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (s = 0; s < CAP_MAX_CAPS; s++)
            if (caps[t][s].alive && caps[t][s].blob == b)
                caps[t][s].alive = 0;
    blobs[b].alive = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    struct cap *c = find_cap(task, handle);
    if (!c)
        return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle) {
    struct cap *c = find_cap(task, handle);
    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len) {
    struct cap *c = find_cap(task, handle);
    struct blob *b;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    b = &blobs[c->blob];
    /* Range rule first, even for len == 0. */
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0; /* no-op: the pointer is not examined */
    if (dst == NULL)
        return -CAP_EFAULT;
    memcpy(dst, b->data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len) {
    struct cap *c = find_cap(task, handle);
    struct blob *b;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT; /* and no byte is written */
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;
    memcpy(b->data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights) {
    struct cap *c = find_cap(task, handle);
    struct cap *nc;
    int s;

    if (!c)
        return -CAP_EINVAL;
    if (!task_valid(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~RIGHTS_MASK) != 0)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM; /* may not confer rights the caller lacks */
    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (!caps[to_task][s].alive)
            break;
    if (s == CAP_MAX_CAPS)
        return -CAP_ENOSPC;

    nc = &caps[to_task][s];
    nc->alive = 1;
    nc->handle = next_handle++;
    nc->uid = next_uid++;
    nc->parent = c->uid;
    nc->blob = c->blob;
    nc->gen = c->gen;
    nc->rights = rights;
    return nc->handle;
}

int cap_revoke(int task, int handle) {
    struct cap *c = find_cap(task, handle);
    int t, s;

    if (!c)
        return -CAP_EINVAL;

    /* Kill every live capability whose ancestor chain reaches c, keeping c
     * itself. Parents are found by uid even after they are killed in this
     * same pass, so the walk is order-independent. */
    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap *k = &caps[t][s];
            struct cap *pc;
            int p;
            if (!k->alive || k->uid == c->uid)
                continue;
            p = k->parent;
            while (p != -1) {
                if (p == c->uid) {
                    k->alive = 0;
                    break;
                }
                pc = find_by_uid(p);
                if (!pc)
                    break;
                p = pc->parent;
            }
        }
    return 0;
}
