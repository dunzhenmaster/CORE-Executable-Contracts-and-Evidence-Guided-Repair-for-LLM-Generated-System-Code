#include "capability.h"

#include <string.h>

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define TOTAL_CAPS (CAP_MAX_TASKS * CAP_MAX_CAPS)

struct cap {
    int valid;
    int handle;   /* unique token value installed in this slot */
    int parent;   /* handle of the capability this one derives from, 0 if none */
    int blob;
    int rights;
};

struct task {
    int used;
    struct cap caps[CAP_MAX_CAPS];
};

struct blob {
    int used;
    int owner;
    unsigned long size;
};

static struct task tasks[CAP_MAX_TASKS];
static struct blob blobs[CAP_MAX_BLOBS];
static unsigned char blob_data[CAP_MAX_BLOBS][CAP_BLOB_BYTES];

/* Never reset, even by cap_init: reused slots must not resurrect old handles. */
static long next_token = 1;

static int task_ok(int task) {
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task].used;
}

static struct cap *lookup(int task, int handle) {
    if (!task_ok(task) || handle < 0) return NULL;
    struct cap *c = &tasks[task].caps[handle % CAP_MAX_CAPS];
    if (!c->valid || c->handle != handle) return NULL;
    return c;
}

static int make_handle(int slot) {
    return (int)(next_token++ * CAP_MAX_CAPS + slot);
}

static int free_cap_slot(int task) {
    for (int i = 0; i < CAP_MAX_CAPS; i++)
        if (!tasks[task].caps[i].valid) return i;
    return -1;
}

int cap_init(void) {
    memset(tasks, 0, sizeof tasks);
    memset(blobs, 0, sizeof blobs);
    return 0;
}

int cap_task_create(void) {
    for (int i = 0; i < CAP_MAX_TASKS; i++) {
        if (!tasks[i].used) {
            tasks[i].used = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes) {
    if (!task_ok(task) || bytes == 0 || bytes > CAP_BLOB_BYTES) return -1;
    int b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++)
        if (!blobs[i].used) { b = i; break; }
    if (b < 0) return -1;
    int slot = free_cap_slot(task);
    if (slot < 0) return -1;

    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;

    struct cap *c = &tasks[task].caps[slot];
    c->valid = 1;
    c->handle = make_handle(slot);
    c->parent = 0;
    c->blob = b;
    c->rights = ALL_RIGHTS;
    return c->handle;
}

int cap_blob_destroy(int task, int handle) {
    struct cap *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    int b = c->blob;
    if (blobs[b].owner != task) return -CAP_EPERM;

    blobs[b].used = 0;
    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int i = 0; i < CAP_MAX_CAPS; i++)
            if (tasks[t].caps[i].valid && tasks[t].caps[i].blob == b)
                tasks[t].caps[i].valid = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    struct cap *c = lookup(task, handle);
    if (!c) return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle) {
    struct cap *c = lookup(task, handle);
    if (!c) return -1;
    return c->rights;
}

static long access(int task, int handle, unsigned long off,
                   void *ptr, unsigned long len, int need, int writing) {
    struct cap *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    if (!(c->rights & need)) return -CAP_EPERM;

    unsigned long size = blobs[c->blob].size;
    if (off > size || len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (!ptr) return -CAP_EFAULT;

    if (writing)
        memcpy(blob_data[c->blob] + off, ptr, len);
    else
        memcpy(ptr, blob_data[c->blob] + off, len);
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len) {
    return access(task, handle, off, dst, len, CAP_READ, 0);
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len) {
    return access(task, handle, off, (void *)src, len, CAP_WRITE, 1);
}

int cap_grant(int task, int handle, int to_task, int rights) {
    struct cap *c = lookup(task, handle);
    if (!c || !task_ok(to_task)) return -CAP_EINVAL;
    if (rights == 0 || (rights & ~ALL_RIGHTS)) return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT)) return -CAP_EPERM;
    if (rights & ~c->rights) return -CAP_EPERM;

    int slot = free_cap_slot(to_task);
    if (slot < 0) return -CAP_ENOSPC;

    struct cap *n = &tasks[to_task].caps[slot];
    n->valid = 1;
    n->handle = make_handle(slot);
    n->parent = c->handle;
    n->blob = c->blob;
    n->rights = rights;
    return n->handle;
}

int cap_revoke(int task, int handle) {
    struct cap *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;

    int dead[TOTAL_CAPS];
    int n = 0;
    dead[n++] = c->handle;

    int changed;
    do {
        changed = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            for (int i = 0; i < CAP_MAX_CAPS; i++) {
                struct cap *d = &tasks[t].caps[i];
                if (!d->valid) continue;
                for (int k = 0; k < n; k++) {
                    if (d->parent == dead[k]) {
                        dead[n++] = d->handle;
                        d->valid = 0;
                        changed = 1;
                        break;
                    }
                }
            }
        }
    } while (changed);
    return 0;
}