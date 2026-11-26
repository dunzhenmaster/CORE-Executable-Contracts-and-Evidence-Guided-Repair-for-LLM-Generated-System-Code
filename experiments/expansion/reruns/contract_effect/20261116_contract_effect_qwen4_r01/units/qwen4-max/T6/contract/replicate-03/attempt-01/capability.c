#include "capability.h"

#include <string.h>

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

struct blob {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

struct cap {
    int used;
    int token;   /* globally unique, never reused: the opaque handle */
    int blob;
    int rights;
    int parent;  /* token of the capability this one was derived from, 0 if none */
};

static int task_used[CAP_MAX_TASKS];
static struct blob blobs[CAP_MAX_BLOBS];
static struct cap caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static unsigned int next_token = 1; /* not reset by cap_init: old handles stay dead */

static int task_valid(int task) {
    return task >= 0 && task < CAP_MAX_TASKS && task_used[task];
}

static int find_cap(int task, int handle) {
    if (!task_valid(task) || handle <= 0) return -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++)
        if (caps[task][i].used && caps[task][i].token == handle)
            return i;
    return -1;
}

static int free_cap_slot(int task) {
    for (int i = 0; i < CAP_MAX_CAPS; i++)
        if (!caps[task][i].used) return i;
    return -1;
}

static int new_token(void) {
    return (int)(next_token++);
}

int cap_init(void) {
    memset(task_used, 0, sizeof task_used);
    memset(blobs, 0, sizeof blobs);
    memset(caps, 0, sizeof caps);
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
    if (!task_valid(task) || bytes == 0 || bytes > CAP_BLOB_BYTES) return -1;
    int b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++)
        if (!blobs[i].used) { b = i; break; }
    if (b < 0) return -1;
    int s = free_cap_slot(task);
    if (s < 0) return -1;

    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;

    struct cap *c = &caps[task][s];
    c->used = 1;
    c->token = new_token();
    c->blob = b;
    c->rights = ALL_RIGHTS;
    c->parent = 0;
    return c->token;
}

int cap_blob_destroy(int task, int handle) {
    int s = find_cap(task, handle);
    if (s < 0) return -CAP_EINVAL;
    int b = caps[task][s].blob;
    if (blobs[b].owner != task) return -CAP_EPERM;

    blobs[b].used = 0;
    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int i = 0; i < CAP_MAX_CAPS; i++)
            if (caps[t][i].used && caps[t][i].blob == b)
                caps[t][i].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    int s = find_cap(task, handle);
    if (s < 0) return (unsigned long)-1;
    return blobs[caps[task][s].blob].size;
}

int cap_rights(int task, int handle) {
    int s = find_cap(task, handle);
    if (s < 0) return -1;
    return caps[task][s].rights;
}

static long access(int task, int handle, unsigned long off, void *buf,
                   unsigned long len, int need, int writing) {
    int s = find_cap(task, handle);
    if (s < 0) return -CAP_EINVAL;
    struct cap *c = &caps[task][s];
    if (!(c->rights & need)) return -CAP_EPERM;

    struct blob *b = &blobs[c->blob];
    if (off > b->size || len > b->size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (buf == NULL) return -CAP_EFAULT;

    if (writing)
        memcpy(b->data + off, buf, (size_t)len);
    else
        memcpy(buf, b->data + off, (size_t)len);
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len) {
    return access(task, handle, off, dst, len, CAP_READ, 0);
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len) {
    return access(task, handle, off, (void *)src, len, CAP_WRITE, 1);
}

int cap_grant(int task, int handle, int to_task, int rights) {
    int s = find_cap(task, handle);
    if (s < 0) return -CAP_EINVAL;
    if (!task_valid(to_task)) return -CAP_EINVAL;
    if (rights == 0 || (rights & ~ALL_RIGHTS) != 0) return -CAP_EINVAL;

    struct cap *src = &caps[task][s];
    if (!(src->rights & CAP_GRANT)) return -CAP_EPERM;
    if ((rights & ~src->rights) != 0) return -CAP_EPERM;

    int d = free_cap_slot(to_task);
    if (d < 0) return -CAP_ENOSPC;

    struct cap *c = &caps[to_task][d];
    c->used = 1;
    c->token = new_token();
    c->blob = src->blob;
    c->rights = rights;
    c->parent = src->token;
    return c->token;
}

int cap_revoke(int task, int handle) {
    int s = find_cap(task, handle);
    if (s < 0) return -CAP_EINVAL;
    int root = caps[task][s].token;

    /* transitively kill every capability derived from root; root itself survives */
    int killed[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int nk = 0;
    killed[nk++] = root;
    int changed;
    do {
        changed = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            for (int i = 0; i < CAP_MAX_CAPS; i++) {
                struct cap *c = &caps[t][i];
                if (!c->used || c->token == root) continue;
                for (int k = 0; k < nk; k++) {
                    if (c->parent == killed[k]) {
                        killed[nk++] = c->token;
                        c->used = 0;
                        changed = 1;
                        break;
                    }
                }
            }
        }
    } while (changed);
    return 0;
}