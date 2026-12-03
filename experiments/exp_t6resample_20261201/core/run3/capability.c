#include "capability.h"

#include <string.h>

/*
 * Fixed-table capability object manager.
 *
 * Handles are opaque tokens drawn from a monotonically increasing counter, so a
 * handle value is never reissued: a revoked or destroyed capability's handle can
 * never match a later capability, even if the underlying slot is recycled.
 */

struct cap_slot {
    int alive;
    int handle;      /* token handed to the caller; >= 0 */
    int blob;        /* index into blobs[] */
    int rights;      /* CAP_READ | CAP_WRITE | CAP_GRANT */
    int parent;      /* handle of the capability this one was derived from, or -1 */
};

struct blob_slot {
    int alive;
    int owner;       /* task that created it */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct cap_slot caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static struct blob_slot blobs[CAP_MAX_BLOBS];
static int task_alive[CAP_MAX_TASKS];

/* Never reset by cap_init(), so stale handle values stay forever unusable. */
static int next_handle = 1;

static void reset_slot(struct cap_slot *s) {
    s->alive = 0;
    s->handle = -1;
    s->blob = -1;
    s->rights = 0;
    s->parent = -1;
}

static int alloc_handle(void) {
    int h = next_handle;
    if (next_handle == 0x7fffffff) {
        /* Overflow guard: skip values that would be negative or collide. */
        next_handle = 1;
    } else {
        next_handle++;
    }
    return h;
}

static int task_valid(int task) {
    return task >= 0 && task < CAP_MAX_TASKS && task_alive[task];
}

/* Slot index in `task`'s table holding `handle`, or -1. */
static int find_slot(int task, int handle) {
    int i;
    if (!task_valid(task) || handle < 0) return -1;
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (caps[task][i].alive && caps[task][i].handle == handle) return i;
    }
    return -1;
}

static int find_free_slot(int task) {
    int i;
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (!caps[task][i].alive) return i;
    }
    return -1;
}

/* Locate a live capability by its handle anywhere in the system. */
static struct cap_slot *find_any(int handle) {
    int t, i;
    if (handle < 0) return NULL;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            if (caps[t][i].alive && caps[t][i].handle == handle) return &caps[t][i];
        }
    }
    return NULL;
}

/* Is `c` derived (directly or transitively) from the capability `root`? */
static int derived_from(const struct cap_slot *c, int root) {
    int p = c->parent;
    int guard = 0;
    int limit = CAP_MAX_TASKS * CAP_MAX_CAPS + 2;

    while (p >= 0 && guard < limit) {
        struct cap_slot *pc;
        if (p == root) return 1;
        pc = find_any(p);
        if (pc == NULL) return 0;
        p = pc->parent;
        guard++;
    }
    return 0;
}

static void kill_slot(struct cap_slot *s) {
    reset_slot(s);
}

/* Invalidate every live capability that points at blob index `bi`. */
static void kill_all_on_blob(int bi) {
    int t, i;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            if (caps[t][i].alive && caps[t][i].blob == bi) kill_slot(&caps[t][i]);
        }
    }
}

int cap_init(void) {
    int t, i, b;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        task_alive[t] = 0;
        for (i = 0; i < CAP_MAX_CAPS; i++) reset_slot(&caps[t][i]);
    }
    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        blobs[b].alive = 0;
        blobs[b].owner = -1;
        blobs[b].size = 0;
        memset(blobs[b].data, 0, sizeof blobs[b].data);
    }
    return 0;
}

int cap_task_create(void) {
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_alive[t]) {
            int i;
            task_alive[t] = 1;
            for (i = 0; i < CAP_MAX_CAPS; i++) reset_slot(&caps[t][i]);
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes) {
    int b, slot;

    if (!task_valid(task)) return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES) return -1;

    slot = find_free_slot(task);
    if (slot < 0) return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!blobs[b].alive) break;
    }
    if (b == CAP_MAX_BLOBS) return -1;

    {
        int h = alloc_handle();

        blobs[b].alive = 1;
        blobs[b].owner = task;
        blobs[b].size = bytes;

        reset_slot(&caps[task][slot]);
        caps[task][slot].alive = 1;
        caps[task][slot].handle = h;
        caps[task][slot].blob = b;
        caps[task][slot].rights = CAP_READ | CAP_WRITE | CAP_GRANT;
        caps[task][slot].parent = -1;
        return h;
    }
}

int cap_blob_destroy(int task, int handle) {
    int si, bi;

    si = find_slot(task, handle);
    if (si < 0) return -CAP_EINVAL;

    bi = caps[task][si].blob;
    if (bi < 0 || bi >= CAP_MAX_BLOBS || !blobs[bi].alive) return -CAP_EINVAL;
    if (blobs[bi].owner != task) return -CAP_EPERM;

    kill_all_on_blob(bi);

    blobs[bi].alive = 0;
    blobs[bi].owner = -1;
    blobs[bi].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    int si = find_slot(task, handle);

    if (si < 0) return (unsigned long)-1;
    return blobs[caps[task][si].blob].size;
}

int cap_rights(int task, int handle) {
    int si = find_slot(task, handle);

    if (si < 0) return -1;
    return caps[task][si].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len) {
    int si;
    int bi;
    unsigned long size;

    si = find_slot(task, handle);
    if (si < 0) return -CAP_EINVAL;
    if (!(caps[task][si].rights & CAP_READ)) return -CAP_EPERM;

    bi = caps[task][si].blob;
    size = blobs[bi].size;

    if (off > size || len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (dst == NULL) return -CAP_EFAULT;

    memcpy(dst, blobs[bi].data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len) {
    int si;
    int bi;
    unsigned long size;

    si = find_slot(task, handle);
    if (si < 0) return -CAP_EINVAL;
    if (!(caps[task][si].rights & CAP_WRITE)) return -CAP_EPERM;

    bi = caps[task][si].blob;
    size = blobs[bi].size;

    if (off > size || len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (src == NULL) return -CAP_EFAULT;

    memcpy(blobs[bi].data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights) {
    int si, di, caller_rights, h;

    si = find_slot(task, handle);
    if (si < 0) return -CAP_EINVAL;

    if (!task_valid(to_task)) return -CAP_EINVAL;
    if (rights <= 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;

    caller_rights = caps[task][si].rights;
    if (!(caller_rights & CAP_GRANT)) return -CAP_EPERM;
    if ((rights & ~caller_rights) != 0) return -CAP_EPERM;

    di = find_free_slot(to_task);
    if (di < 0) return -CAP_ENOSPC;

    h = alloc_handle();

    reset_slot(&caps[to_task][di]);
    caps[to_task][di].alive = 1;
    caps[to_task][di].handle = h;
    caps[to_task][di].blob = caps[task][si].blob;
    caps[to_task][di].rights = rights;
    caps[to_task][di].parent = caps[task][si].handle;
    return h;
}

int cap_revoke(int task, int handle) {
    unsigned char kill[CAP_MAX_TASKS][CAP_MAX_CAPS];
    int si, root, t, i;

    si = find_slot(task, handle);
    if (si < 0) return -CAP_EINVAL;

    root = caps[task][si].handle;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            kill[t][i] = 0;
            if (!caps[t][i].alive) continue;
            if (t == task && i == si) continue;
            if (derived_from(&caps[t][i], root)) kill[t][i] = 1;
        }
    }

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            if (kill[t][i]) kill_slot(&caps[t][i]);
        }
    }
    return 0;
}
