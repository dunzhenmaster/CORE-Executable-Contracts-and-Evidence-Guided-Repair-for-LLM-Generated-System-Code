#include "capability.h"

#include <string.h>

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

typedef struct {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} Blob;

typedef struct {
    int used;
    int blob;
    int rights;
    unsigned gen;
    int p_task;
    int p_slot;
    unsigned p_gen;
} Cap;

static int task_used[CAP_MAX_TASKS];
static Blob blobs[CAP_MAX_BLOBS];
static Cap caps[CAP_MAX_TASKS][CAP_MAX_CAPS];

static int task_ok(int task) {
    return task >= 0 && task < CAP_MAX_TASKS && task_used[task];
}

/* Handle layout: generation << 6 | task << 3 | slot. Generation 0 is never
 * issued, so a handle minted before a slot was recycled can never match. */
static int make_handle(int task, int slot, unsigned gen) {
    return (int)((gen << 6) | ((unsigned)task << 3) | (unsigned)slot);
}

static Cap *lookup(int task, int handle) {
    if (handle < 0 || !task_ok(task)) return NULL;
    unsigned h = (unsigned)handle;
    int slot = (int)(h & 7u);
    int htask = (int)((h >> 3) & 7u);
    unsigned gen = h >> 6;
    if (htask != task || slot >= CAP_MAX_CAPS || gen == 0) return NULL;
    Cap *c = &caps[task][slot];
    if (!c->used || c->gen != gen) return NULL;
    return c;
}

static void invalidate(int task, int slot) {
    Cap *c = &caps[task][slot];
    c->used = 0;
    c->gen++;
    c->p_task = -1;
}

static int install(int task, int blob, int rights, int p_task, int p_slot, unsigned p_gen) {
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        Cap *c = &caps[task][s];
        if (c->used) continue;
        c->gen++;
        c->used = 1;
        c->blob = blob;
        c->rights = rights;
        c->p_task = p_task;
        c->p_slot = p_slot;
        c->p_gen = p_gen;
        return make_handle(task, s, c->gen);
    }
    return -CAP_ENOSPC;
}

static void kill_descendants(int task, int slot, unsigned gen) {
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            Cap *c = &caps[t][s];
            if (!c->used) continue;
            if (c->p_task == task && c->p_slot == slot && c->p_gen == gen) {
                unsigned child_gen = c->gen;
                invalidate(t, s);
                kill_descendants(t, s, child_gen);
            }
        }
    }
}

int cap_init(void) {
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        task_used[t] = 0;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            caps[t][s].used = 0;
            caps[t][s].gen++;
            caps[t][s].p_task = -1;
        }
    }
    for (int b = 0; b < CAP_MAX_BLOBS; b++) blobs[b].used = 0;
    return 0;
}

int cap_task_create(void) {
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_used[t]) {
            task_used[t] = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes) {
    if (!task_ok(task) || bytes < 1 || bytes > CAP_BLOB_BYTES) return -1;
    int b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].used) { b = i; break; }
    }
    if (b < 0) return -1;
    int h = install(task, b, CAP_ALL_RIGHTS, -1, 0, 0);
    if (h < 0) return -1;
    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    return h;
}

int cap_blob_destroy(int task, int handle) {
    Cap *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    Blob *blob = &blobs[c->blob];
    if (blob->owner != task) return -CAP_EPERM;
    int b = c->blob;
    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int s = 0; s < CAP_MAX_CAPS; s++)
            if (caps[t][s].used && caps[t][s].blob == b)
                invalidate(t, s);
    blob->used = 0;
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

static long transfer(int task, int handle, unsigned long off, void *ptr,
                     unsigned long len, int right, int writing) {
    Cap *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    if (!(c->rights & right)) return -CAP_EPERM;
    unsigned long size = blobs[c->blob].size;
    if (off > size || len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (!ptr) return -CAP_EFAULT;
    if (writing)
        memcpy(blobs[c->blob].data + off, ptr, (size_t)len);
    else
        memcpy(ptr, blobs[c->blob].data + off, (size_t)len);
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
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0) return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT) || (rights & ~c->rights) != 0) return -CAP_EPERM;
    if (!task_ok(to_task)) return -CAP_EINVAL;
    unsigned h = (unsigned)handle;
    int slot = (int)(h & 7u);
    return install(to_task, c->blob, rights, task, slot, c->gen);
}

int cap_revoke(int task, int handle) {
    Cap *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    unsigned h = (unsigned)handle;
    int slot = (int)(h & 7u);
    kill_descendants(task, slot, c->gen);
    return 0;
}