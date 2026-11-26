#include "capability.h"

#include <string.h>

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define CAP_IDX_BITS   6  /* CAP_MAX_TASKS * CAP_MAX_CAPS == 48 <= 64 */
#define CAP_IDX_MASK   ((1u << CAP_IDX_BITS) - 1u)
#define CAP_SERIAL_MAX (0x7fffffffu >> CAP_IDX_BITS)

typedef struct {
    int used;
    int blob;
    int rights;
    unsigned int serial;
    unsigned int parent; /* serial of the capability this one was derived from, 0 for roots */
} Cap;

typedef struct {
    int used;
    Cap caps[CAP_MAX_CAPS];
} Task;

typedef struct {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} Blob;

static Task tasks[CAP_MAX_TASKS];
static Blob blobs[CAP_MAX_BLOBS];
/* Never reset, so handles invalidated by destroy/revoke/init stay unusable
 * even when slots are reused. */
static unsigned int next_serial = 1;

static int task_valid(int task) {
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task].used;
}

static Cap *lookup(int task, int handle) {
    if (!task_valid(task) || handle < 0) return NULL;
    unsigned int idx = (unsigned int)handle & CAP_IDX_MASK;
    if (idx < (unsigned int)task * CAP_MAX_CAPS ||
        idx >= (unsigned int)(task + 1) * CAP_MAX_CAPS)
        return NULL;
    Cap *c = &tasks[task].caps[idx % CAP_MAX_CAPS];
    if (!c->used || c->serial != ((unsigned int)handle >> CAP_IDX_BITS))
        return NULL;
    return c;
}

static int encode_handle(int task, int slot, unsigned int serial) {
    return (int)((serial << CAP_IDX_BITS) |
                 (unsigned int)(task * CAP_MAX_CAPS + slot));
}

/* Returns 0 and fills *out_handle, or -CAP_ENOSPC. */
static int install_cap(int task, int blob, int rights, unsigned int parent,
                       int *out_handle) {
    if (next_serial > CAP_SERIAL_MAX) return -CAP_ENOSPC;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        Cap *c = &tasks[task].caps[s];
        if (c->used) continue;
        c->used = 1;
        c->blob = blob;
        c->rights = rights;
        c->serial = next_serial++;
        c->parent = parent;
        *out_handle = encode_handle(task, s, c->serial);
        return 0;
    }
    return -CAP_ENOSPC;
}

int cap_init(void) {
    memset(tasks, 0, sizeof(tasks));
    memset(blobs, 0, sizeof(blobs));
    return 0;
}

int cap_task_create(void) {
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (tasks[t].used) continue;
        tasks[t].used = 1;
        return t;
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes) {
    if (!task_valid(task) || bytes < 1 || bytes > CAP_BLOB_BYTES) return -1;
    int b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].used) { b = i; break; }
    }
    if (b < 0) return -1;
    int handle;
    if (install_cap(task, b, CAP_ALL_RIGHTS, 0, &handle) != 0) return -1;
    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    return handle;
}

int cap_blob_destroy(int task, int handle) {
    Cap *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    int b = c->blob;
    if (blobs[b].owner != task) return -CAP_EPERM;
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            Cap *k = &tasks[t].caps[s];
            if (k->used && k->blob == b) k->used = 0;
        }
    }
    blobs[b].used = 0;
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

static long access(int task, int handle, unsigned long off, void *buf,
                   unsigned long len, int right, int is_write) {
    Cap *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    if (!(c->rights & right)) return -CAP_EPERM;
    Blob *bl = &blobs[c->blob];
    if (off > bl->size || len > bl->size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (!buf) return -CAP_EFAULT;
    if (is_write)
        memcpy(bl->data + off, buf, len);
    else
        memcpy(buf, bl->data + off, len);
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len) {
    return access(task, handle, off, dst, len, CAP_READ, 0);
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len) {
    return access(task, handle, off, (void *)src, len, CAP_WRITE, 1);
}

int cap_grant(int task, int handle, int to_task, int rights) {
    Cap *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    if (!task_valid(to_task)) return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0) return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT)) return -CAP_EPERM;
    if ((rights & ~c->rights) != 0) return -CAP_EPERM;
    int new_handle;
    int rc = install_cap(to_task, c->blob, rights, c->serial, &new_handle);
    if (rc != 0) return rc;
    return new_handle;
}

int cap_revoke(int task, int handle) {
    Cap *c = lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    unsigned int target = c->serial;
    unsigned int revoked[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int n = 0;
    revoked[n++] = target;
    int changed;
    do {
        changed = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            for (int s = 0; s < CAP_MAX_CAPS; s++) {
                Cap *k = &tasks[t].caps[s];
                if (!k->used || k->serial == target) continue;
                for (int i = 0; i < n; i++) {
                    if (k->parent != revoked[i]) continue;
                    revoked[n++] = k->serial;
                    k->used = 0;
                    changed = 1;
                    break;
                }
            }
        }
    } while (changed);
    return 0;
}