#include "capability.h"

/*
 * All bookkeeping lives in fixed tables below. No allocator, no threads,
 * no signals/atomics.
 *
 * Handles are opaque tokens drawn from a monotonically increasing counter
 * and are never reused, so an invalidated/revoked handle value stays a bad
 * handle even if slots are reused later.
 */

typedef struct {
    int used;
    int blob;          /* index into blobs[], -1 when free */
    int handle;        /* opaque token presented to callers */
    int rights;        /* CAP_* bitmask */
    int parent_task;   /* capability this one was derived from, -1 = root */
    int parent_slot;
} cap_slot_t;

typedef struct {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_t;

static int task_used[CAP_MAX_TASKS];
static blob_t blobs[CAP_MAX_BLOBS];
static cap_slot_t caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static int next_handle;

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

int cap_init(void) {
    int i, j;
    for (i = 0; i < CAP_MAX_TASKS; i++) {
        task_used[i] = 0;
        for (j = 0; j < CAP_MAX_CAPS; j++) {
            caps[i][j].used = 0;
            caps[i][j].blob = -1;
            caps[i][j].handle = 0;
            caps[i][j].rights = 0;
            caps[i][j].parent_task = -1;
            caps[i][j].parent_slot = -1;
        }
    }
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        blobs[i].used = 0;
        blobs[i].owner = -1;
        blobs[i].size = 0;
    }
    next_handle = 1;
    return 0;
}

static int task_valid(int task) {
    return task >= 0 && task < CAP_MAX_TASKS && task_used[task];
}

/* Locate the slot holding `handle` in `task`'s table, or -1. */
static int slot_find(int task, int handle) {
    int j;
    if (!task_valid(task)) return -1;
    for (j = 0; j < CAP_MAX_CAPS; j++) {
        if (caps[task][j].used && caps[task][j].handle == handle)
            return j;
    }
    return -1;
}

static int slot_alloc(int task) {
    int j;
    for (j = 0; j < CAP_MAX_CAPS; j++) {
        if (!caps[task][j].used) return j;
    }
    return -1;
}

int cap_task_create(void) {
    int i;
    for (i = 0; i < CAP_MAX_TASKS; i++) {
        if (!task_used[i]) {
            task_used[i] = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes) {
    int b, s, bi;
    if (!task_valid(task)) return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES) return -1;
    b = -1;
    for (bi = 0; bi < CAP_MAX_BLOBS; bi++) {
        if (!blobs[bi].used) { b = bi; break; }
    }
    if (b < 0) return -1;
    s = slot_alloc(task);
    if (s < 0) return -1;
    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    caps[task][s].used = 1;
    caps[task][s].blob = b;
    caps[task][s].handle = next_handle++;
    caps[task][s].rights = CAP_ALL_RIGHTS;
    caps[task][s].parent_task = -1;
    caps[task][s].parent_slot = -1;
    return caps[task][s].handle;
}

/* Invalidate every capability on blob b in every task. */
static void blob_invalidate_caps(int b) {
    int i, j;
    for (i = 0; i < CAP_MAX_TASKS; i++) {
        for (j = 0; j < CAP_MAX_CAPS; j++) {
            if (caps[i][j].used && caps[i][j].blob == b) {
                caps[i][j].used = 0;
                caps[i][j].blob = -1;
                caps[i][j].handle = 0;
                caps[i][j].rights = 0;
                caps[i][j].parent_task = -1;
                caps[i][j].parent_slot = -1;
            }
        }
    }
}

int cap_blob_destroy(int task, int handle) {
    int s, b;
    s = slot_find(task, handle);
    if (s < 0) return -CAP_EINVAL;
    b = caps[task][s].blob;
    if (b < 0 || !blobs[b].used) return -CAP_EINVAL;
    if (blobs[b].owner != task) return -CAP_EPERM;
    blob_invalidate_caps(b);
    blobs[b].used = 0;
    blobs[b].owner = -1;
    blobs[b].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    int s, b;
    s = slot_find(task, handle);
    if (s < 0) return (unsigned long)-1;
    b = caps[task][s].blob;
    if (b < 0 || !blobs[b].used) return (unsigned long)-1;
    return blobs[b].size;
}

int cap_rights(int task, int handle) {
    int s;
    s = slot_find(task, handle);
    if (s < 0) return -1;
    return caps[task][s].rights;
}

static long byte_access(int task, int handle, unsigned long off,
                        void *buf, unsigned long len, int is_write) {
    int s, b;
    unsigned long size;
    unsigned char *p = (unsigned char *)buf;
    s = slot_find(task, handle);
    if (s < 0) return -CAP_EINVAL;
    if (!(caps[task][s].rights & (is_write ? CAP_WRITE : CAP_READ)))
        return -CAP_EPERM;
    b = caps[task][s].blob;
    if (b < 0 || !blobs[b].used) return -CAP_EINVAL;
    size = blobs[b].size;
    if (off > size || len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (is_write) {
        unsigned long k;
        for (k = 0; k < len; k++) blobs[b].data[off + k] = ((const unsigned char *)buf)[k];
    } else {
        unsigned long k;
        for (k = 0; k < len; k++) p[k] = blobs[b].data[off + k];
    }
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len) {
    return byte_access(task, handle, off, dst, len, 0);
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len) {
    return byte_access(task, handle, off, (void *)src, len, 1);
}

int cap_grant(int task, int handle, int to_task, int rights) {
    int s, t;
    if (!task_valid(to_task)) return -CAP_EINVAL;
    s = slot_find(task, handle);
    if (s < 0) return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS)) return -CAP_EINVAL;
    if (!(caps[task][s].rights & CAP_GRANT)) return -CAP_EPERM;
    if (rights & ~caps[task][s].rights) return -CAP_EPERM;
    t = slot_alloc(to_task);
    if (t < 0) return -CAP_ENOSPC;
    caps[to_task][t].used = 1;
    caps[to_task][t].blob = caps[task][s].blob;
    caps[to_task][t].handle = next_handle++;
    caps[to_task][t].rights = rights;
    caps[to_task][t].parent_task = task;
    caps[to_task][t].parent_slot = s;
    return caps[to_task][t].handle;
}

/* True if (ti, tj) is (si, sj) or was derived from it, directly or
 * transitively, in the current intact graph. */
static int is_source_or_descendant(int si, int sj, int ti, int tj) {
    int i = ti, j = tj, hops = 0;
    while (i >= 0 && j >= 0 && hops <= CAP_MAX_TASKS * CAP_MAX_CAPS) {
        if (i == si && j == sj) return 1;
        if (!caps[i][j].used) return 0;
        i = caps[i][j].parent_task;
        j = caps[i][j].parent_slot;
        hops++;
    }
    return 0;
}

int cap_revoke(int task, int handle) {
    int s, i, j;
    s = slot_find(task, handle);
    if (s < 0) return -CAP_EINVAL;
    /* Mark every capability derived from (task, s) in every task. The
     * graph is intact while we compute the closure, so parent chains are
     * trustworthy; then remove the marked ones in one pass. */
    for (i = 0; i < CAP_MAX_TASKS; i++) {
        for (j = 0; j < CAP_MAX_CAPS; j++) {
            if (caps[i][j].used && !(i == task && j == s) &&
                is_source_or_descendant(task, s, i, j)) {
                caps[i][j].used = 0;
                caps[i][j].blob = -1;
                caps[i][j].handle = 0;
                caps[i][j].rights = 0;
                caps[i][j].parent_task = -1;
                caps[i][j].parent_slot = -1;
            }
        }
    }
    return 0;
}
