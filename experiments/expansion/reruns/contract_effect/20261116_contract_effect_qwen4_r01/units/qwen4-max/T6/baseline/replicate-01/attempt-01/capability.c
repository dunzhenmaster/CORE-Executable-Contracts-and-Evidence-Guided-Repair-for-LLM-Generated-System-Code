#include "capability.h"

#include <string.h>

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

typedef struct {
    int valid;
    unsigned long gen; /* bumped on every install into this slot */
    int blob;
    int rights;
    int parent; /* encoded handle of the cap this was derived from, or -1 */
} cap_slot;

typedef struct {
    int alive;
    cap_slot caps[CAP_MAX_CAPS];
} task_ent;

typedef struct {
    int alive;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_ent;

static task_ent tasks[CAP_MAX_TASKS];
static blob_ent blobs[CAP_MAX_BLOBS];

/* handle = task (3 bits) | slot (3 bits) | generation (24 bits) */
static int encode_handle(int task, int slot, unsigned long gen) {
    return (task << 27) | (slot << 24) | (int)(gen & 0xFFFFFFu);
}

static int task_ok(int task) {
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task].alive;
}

static cap_slot *lookup(int task, int handle) {
    if (!task_ok(task) || handle < 0) return NULL;
    int htask = handle >> 27;
    int slot = (handle >> 24) & 7;
    unsigned long gen = (unsigned long)(handle & 0xFFFFFF);
    if (htask != task) return NULL;
    cap_slot *c = &tasks[task].caps[slot];
    if (!c->valid || (c->gen & 0xFFFFFFu) != gen) return NULL;
    return c;
}

int cap_init(void) {
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        tasks[t].alive = 0;
        for (int s = 0; s < CAP_MAX_CAPS; s++)
            tasks[t].caps[s].valid = 0;
        /* slot generations stay monotonic so old handles never revive */
    }
    for (int b = 0; b < CAP_MAX_BLOBS; b++)
        blobs[b].alive = 0;
    return 0;
}

int cap_task_create(void) {
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].alive) {
            tasks[t].alive = 1;
            return t;
        }
    }
    return -1;
}

static int install_cap(int task, int blob, int rights, int parent) {
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        cap_slot *c = &tasks[task].caps[s];
        if (!c->valid) {
            c->valid = 1;
            c->gen++;
            c->blob = blob;
            c->rights = rights;
            c->parent = parent;
            return encode_handle(task, s, c->gen);
        }
    }
    return -CAP_ENOSPC;
}

int cap_blob_create(int task, unsigned long bytes) {
    if (!task_ok(task) || bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;
    int b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].alive) { b = i; break; }
    }
    if (b < 0) return -1;
    int h = install_cap(task, b, ALL_RIGHTS, -1);
    if (h < 0) return -1;
    blobs[b].alive = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    return h;
}

int cap_blob_destroy(int task, int handle) {
    cap_slot *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    blob_ent *bl = &blobs[c->blob];
    if (bl->owner != task) return -CAP_EPERM;
    int b = c->blob;
    bl->alive = 0;
    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int s = 0; s < CAP_MAX_CAPS; s++)
            if (tasks[t].caps[s].valid && tasks[t].caps[s].blob == b)
                tasks[t].caps[s].valid = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    cap_slot *c = lookup(task, handle);
    if (!c) return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle) {
    cap_slot *c = lookup(task, handle);
    if (!c) return -1;
    return c->rights;
}

static long transfer(int task, int handle, unsigned long off,
                     void *buf, unsigned long len, int right, int writing) {
    cap_slot *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    if (!(c->rights & right)) return -CAP_EPERM;
    blob_ent *bl = &blobs[c->blob];
    if (off > bl->size || len > bl->size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (!buf) return -CAP_EFAULT;
    if (writing)
        memcpy(bl->data + off, buf, (size_t)len);
    else
        memcpy(buf, bl->data + off, (size_t)len);
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len) {
    return transfer(task, handle, off, dst, len, CAP_READ, 0);
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len) {
    return transfer(task, handle, off, (void *)src, len, CAP_WRITE, 1);
}

int cap_grant(int task, int handle, int to_task, int rights) {
    if (rights == 0 || (rights & ~ALL_RIGHTS) != 0) return -CAP_EINVAL;
    cap_slot *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    if (!task_ok(to_task)) return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT)) return -CAP_EPERM;
    if ((rights & ~c->rights) != 0) return -CAP_EPERM;
    return install_cap(to_task, c->blob, rights, handle);
}

int cap_revoke(int task, int handle) {
    cap_slot *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;

    int doomed[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int n = 0;
    doomed[n++] = handle;
    int changed = 1;
    while (changed) {
        changed = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            for (int s = 0; s < CAP_MAX_CAPS; s++) {
                cap_slot *k = &tasks[t].caps[s];
                if (!k->valid || k->parent < 0) continue;
                int h = encode_handle(t, s, k->gen);
                int listed = 0;
                for (int i = 0; i < n; i++)
                    if (doomed[i] == h) { listed = 1; break; }
                if (listed) continue;
                for (int i = 0; i < n; i++) {
                    if (doomed[i] == k->parent) {
                        doomed[n++] = h;
                        changed = 1;
                        break;
                    }
                }
            }
        }
    }
    for (int i = 1; i < n; i++) {
        int t = doomed[i] >> 27;
        int s = (doomed[i] >> 24) & 7;
        tasks[t].caps[s].valid = 0;
    }
    return 0;
}