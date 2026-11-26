#include "capability.h"

#include <string.h>

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define TOTAL_CAPS (CAP_MAX_TASKS * CAP_MAX_CAPS)

typedef struct {
    int valid;
    int handle;
    int blob;
    int rights;
    int parent; /* handle of the capability this one was derived from, 0 if root */
} Cap;

typedef struct {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} Blob;

static int task_used[CAP_MAX_TASKS];
static Cap caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static Blob blobs[CAP_MAX_BLOBS];
static int next_handle;

int cap_init(void) {
    memset(task_used, 0, sizeof task_used);
    memset(caps, 0, sizeof caps);
    memset(blobs, 0, sizeof blobs);
    next_handle = 1;
    return 0;
}

static int task_ok(int task) {
    return task >= 0 && task < CAP_MAX_TASKS && task_used[task];
}

/* Handles are globally unique tokens: a value never repeats, so a handle can
 * only ever match the slot it was issued for, in the task it was issued to,
 * and an invalidated handle stays dead even after slot reuse. */
static Cap *find_cap(int task, int handle) {
    if (!task_ok(task) || handle <= 0) return NULL;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        Cap *c = &caps[task][i];
        if (c->valid && c->handle == handle) return c;
    }
    return NULL;
}

int cap_task_create(void) {
    for (int i = 0; i < CAP_MAX_TASKS; i++) {
        if (!task_used[i]) {
            task_used[i] = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes) {
    if (!task_ok(task) || bytes == 0 || bytes > CAP_BLOB_BYTES) return -1;

    int bs = -1, cs = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++)
        if (!blobs[i].used) { bs = i; break; }
    for (int i = 0; i < CAP_MAX_CAPS; i++)
        if (!caps[task][i].valid) { cs = i; break; }
    if (bs < 0 || cs < 0) return -1;

    Blob *b = &blobs[bs];
    b->used = 1;
    b->owner = task;
    b->size = bytes;

    Cap *c = &caps[task][cs];
    c->valid = 1;
    c->handle = next_handle++;
    c->blob = bs;
    c->rights = ALL_RIGHTS;
    c->parent = 0;
    return c->handle;
}

int cap_blob_destroy(int task, int handle) {
    Cap *c = find_cap(task, handle);
    if (!c) return -CAP_EINVAL;
    Blob *b = &blobs[c->blob];
    if (b->owner != task) return -CAP_EPERM;

    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int i = 0; i < CAP_MAX_CAPS; i++)
            if (caps[t][i].valid && caps[t][i].blob == c->blob)
                caps[t][i].valid = 0;
    b->used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    Cap *c = find_cap(task, handle);
    if (!c) return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle) {
    Cap *c = find_cap(task, handle);
    if (!c) return -1;
    return c->rights;
}

static long transfer(int task, int handle, unsigned long off, void *ptr,
                     unsigned long len, int need, int writing) {
    Cap *c = find_cap(task, handle);
    if (!c) return -CAP_EINVAL;
    if (!(c->rights & need)) return -CAP_EPERM;

    Blob *b = &blobs[c->blob];
    if (off > b->size || len > b->size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (!ptr) return -CAP_EFAULT;

    if (writing) memcpy(b->data + off, ptr, len);
    else memcpy(ptr, b->data + off, len);
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len) {
    return transfer(task, handle, off, dst, len, CAP_READ, 0);
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len) {
    return transfer(task, handle, off, (void *)src, len, CAP_WRITE, 1);
}

int cap_grant(int task, int handle, int to_task, int rights) {
    Cap *c = find_cap(task, handle);
    if (!c || !task_ok(to_task) || rights == 0 || (rights & ~ALL_RIGHTS))
        return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT) || (rights & ~c->rights))
        return -CAP_EPERM;

    int cs = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++)
        if (!caps[to_task][i].valid) { cs = i; break; }
    if (cs < 0) return -CAP_ENOSPC;

    Cap *n = &caps[to_task][cs];
    n->valid = 1;
    n->handle = next_handle++;
    n->blob = c->blob;
    n->rights = rights;
    n->parent = c->handle;
    return n->handle;
}

int cap_revoke(int task, int handle) {
    if (!find_cap(task, handle)) return -CAP_EINVAL;

    int dead[TOTAL_CAPS];
    int n = 0;
    dead[n++] = handle;

    int changed;
    do {
        changed = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            for (int i = 0; i < CAP_MAX_CAPS; i++) {
                Cap *c = &caps[t][i];
                if (!c->valid) continue;
                for (int k = 0; k < n; k++) {
                    if (c->parent == dead[k]) {
                        c->valid = 0;
                        dead[n++] = c->handle;
                        changed = 1;
                        break;
                    }
                }
            }
        }
    } while (changed);
    return 0;
}