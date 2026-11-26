#include "capability.h"

#include <limits.h>
#include <string.h>

#define CAP_SLOTS (CAP_MAX_TASKS * CAP_MAX_CAPS)
#define SLOT_BITS 6
#define SLOT_MASK ((1 << SLOT_BITS) - 1)
#define GEN_MAX   (INT_MAX >> SLOT_BITS)

typedef struct {
    int active;
} Task;

typedef struct {
    int active;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} Blob;

typedef struct {
    int active;
    int task;
    int blob;
    int rights;
    int parent_id; /* unique id of the capability this was derived from, -1 for root */
    unsigned gen;  /* per-slot generation, never reused */
} Cap;

static Task tasks[CAP_MAX_TASKS];
static Blob blobs[CAP_MAX_BLOBS];
static Cap caps[CAP_SLOTS];

int cap_init(void) {
    memset(tasks, 0, sizeof(tasks));
    memset(blobs, 0, sizeof(blobs));
    memset(caps, 0, sizeof(caps));
    return 0;
}

static int task_valid(int task) {
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task].active;
}

static Cap *lookup(int task, int handle) {
    if (!task_valid(task) || handle < 0) return NULL;
    int slot = handle & SLOT_MASK;
    if (slot >= CAP_SLOTS) return NULL;
    Cap *c = &caps[slot];
    if (!c->active || c->task != task) return NULL;
    if ((unsigned)(handle >> SLOT_BITS) != c->gen) return NULL;
    return c;
}

static int cap_id(const Cap *c) {
    return (int)((c->gen << SLOT_BITS) | (unsigned)(c - caps));
}

/* Allocate a free slot for `task`; returns slot index or -1. */
static int alloc_slot(int task) {
    for (int i = task * CAP_MAX_CAPS; i < (task + 1) * CAP_MAX_CAPS; i++) {
        if (!caps[i].active && caps[i].gen < GEN_MAX) return i;
    }
    return -1;
}

static int install_cap(int slot, int task, int blob, int rights, int parent_id) {
    Cap *c = &caps[slot];
    c->gen++;
    c->active = 1;
    c->task = task;
    c->blob = blob;
    c->rights = rights;
    c->parent_id = parent_id;
    return cap_id(c);
}

int cap_task_create(void) {
    for (int i = 0; i < CAP_MAX_TASKS; i++) {
        if (!tasks[i].active) {
            tasks[i].active = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes) {
    if (!task_valid(task) || bytes == 0 || bytes > CAP_BLOB_BYTES) return -1;
    int bslot = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].active) { bslot = i; break; }
    }
    if (bslot < 0) return -1;
    int cslot = alloc_slot(task);
    if (cslot < 0) return -1;

    Blob *b = &blobs[bslot];
    b->active = 1;
    b->owner = task;
    b->size = bytes;
    return install_cap(cslot, task, bslot, CAP_READ | CAP_WRITE | CAP_GRANT, -1);
}

int cap_blob_destroy(int task, int handle) {
    Cap *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    Blob *b = &blobs[c->blob];
    if (b->owner != task) return -CAP_EPERM;
    b->active = 0;
    for (int i = 0; i < CAP_SLOTS; i++) {
        if (caps[i].active && caps[i].blob == c->blob) caps[i].active = 0;
    }
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    Cap *c = lookup(task, handle);
    if (!c) return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle) {
    Cap *c = lookup(task, handle);
    if (!c) return -1;
    return c->rights;
}

static long transfer(int task, int handle, unsigned long off,
                     void *buf, unsigned long len, int need_right, int writing) {
    Cap *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    if (!(c->rights & need_right)) return -CAP_EPERM;
    Blob *b = &blobs[c->blob];
    if (off > b->size || len > b->size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (!buf) return -CAP_EFAULT;
    if (writing) memcpy(b->data + off, buf, len);
    else memcpy(buf, b->data + off, len);
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len) {
    return transfer(task, handle, off, dst, len, CAP_READ, 0);
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len) {
    return transfer(task, handle, off, (void *)src, len, CAP_WRITE, 1);
}

int cap_grant(int task, int handle, int to_task, int rights) {
    Cap *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    if (!task_valid(to_task)) return -CAP_EINVAL;
    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT))) return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT)) return -CAP_EPERM;
    if (rights & ~c->rights) return -CAP_EPERM;
    int slot = alloc_slot(to_task);
    if (slot < 0) return -CAP_ENOSPC;
    return install_cap(slot, to_task, c->blob, rights, cap_id(c));
}

int cap_revoke(int task, int handle) {
    Cap *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;

    int revoked[CAP_SLOTS];
    int n = 0;
    revoked[n++] = cap_id(c);

    int changed;
    do {
        changed = 0;
        for (int i = 0; i < CAP_SLOTS; i++) {
            Cap *d = &caps[i];
            if (!d->active || d == c) continue;
            for (int j = 0; j < n; j++) {
                if (d->parent_id == revoked[j]) {
                    d->active = 0;
                    revoked[n++] = cap_id(d);
                    changed = 1;
                    break;
                }
            }
        }
    } while (changed);
    return 0;
}