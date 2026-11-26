#include "capability.h"

#include <string.h>

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define CAP_TOTAL_CAPS (CAP_MAX_TASKS * CAP_MAX_CAPS)

typedef struct {
    int used;
} task_t;

typedef struct {
    int used;
    int owner;
    unsigned long size;
    unsigned int gen;
    unsigned char data[CAP_BLOB_BYTES];
} blob_t;

typedef struct {
    int used;
    unsigned int gen;
    int blob;
    unsigned int blob_gen;
    int rights;
    int has_parent;
    int parent_task;
    int parent_slot;
    unsigned int parent_gen;
} cap_t;

static task_t tasks[CAP_MAX_TASKS];
static blob_t blobs[CAP_MAX_BLOBS];
static cap_t caps[CAP_MAX_TASKS][CAP_MAX_CAPS];

/* Monotonic across cap_init so stale handles can never validate again. */
static unsigned int next_gen = 1;

static unsigned int fresh_gen(void) {
    unsigned int g = next_gen++;
    if (g == 0) g = next_gen++;
    return g;
}

static int make_handle(int task, int slot, unsigned int gen) {
    return (int)((gen << 6) | ((unsigned int)task << 3) | (unsigned int)slot);
}

static int task_valid(int task) {
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task].used;
}

static cap_t *resolve(int task, int handle) {
    if (handle < 0 || !task_valid(task)) return NULL;
    unsigned int h = (unsigned int)handle;
    int slot = (int)(h & 7u);
    int htask = (int)((h >> 3) & 7u);
    unsigned int gen = h >> 6;
    if (htask != task || gen == 0) return NULL;
    cap_t *c = &caps[task][slot];
    if (!c->used || c->gen != gen) return NULL;
    blob_t *b = &blobs[c->blob];
    if (!b->used || b->gen != c->blob_gen) return NULL;
    return c;
}

int cap_init(void) {
    memset(tasks, 0, sizeof tasks);
    memset(blobs, 0, sizeof blobs);
    memset(caps, 0, sizeof caps);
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
    if (!task_valid(task) || bytes < 1 || bytes > CAP_BLOB_BYTES) return -1;
    int bi = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].used) { bi = i; break; }
    }
    if (bi < 0) return -1;
    int si = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!caps[task][i].used) { si = i; break; }
    }
    if (si < 0) return -1;

    blob_t *b = &blobs[bi];
    b->used = 1;
    b->owner = task;
    b->size = bytes;
    b->gen = fresh_gen();

    cap_t *c = &caps[task][si];
    c->used = 1;
    c->gen = fresh_gen();
    c->blob = bi;
    c->blob_gen = b->gen;
    c->rights = CAP_ALL_RIGHTS;
    c->has_parent = 0;
    return make_handle(task, si, c->gen);
}

static void invalidate_cap(int task, int slot) {
    caps[task][slot].used = 0;
}

int cap_blob_destroy(int task, int handle) {
    cap_t *c = resolve(task, handle);
    if (!c) return -CAP_EINVAL;
    int bi = c->blob;
    if (blobs[bi].owner != task) return -CAP_EPERM;
    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int s = 0; s < CAP_MAX_CAPS; s++)
            if (caps[t][s].used && caps[t][s].blob == bi)
                invalidate_cap(t, s);
    blobs[bi].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    cap_t *c = resolve(task, handle);
    if (!c) return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle) {
    cap_t *c = resolve(task, handle);
    if (!c) return -1;
    return c->rights;
}

static long transfer(int task, int handle, unsigned long off,
                     void *ptr, unsigned long len, int right, int writing) {
    cap_t *c = resolve(task, handle);
    if (!c) return -CAP_EINVAL;
    if (!(c->rights & right)) return -CAP_EPERM;
    unsigned long size = blobs[c->blob].size;
    if (off > size || len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (!ptr) return -CAP_EFAULT;
    unsigned char *base = blobs[c->blob].data + off;
    if (writing) memcpy(base, ptr, len);
    else memcpy(ptr, base, len);
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len) {
    return transfer(task, handle, off, dst, len, CAP_READ, 0);
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len) {
    return transfer(task, handle, off, (void *)src, len, CAP_WRITE, 1);
}

int cap_grant(int task, int handle, int to_task, int rights) {
    cap_t *c = resolve(task, handle);
    if (!c) return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0) return -CAP_EINVAL;
    if (!task_valid(to_task)) return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT)) return -CAP_EPERM;
    if ((rights & ~c->rights) != 0) return -CAP_EPERM;

    int si = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!caps[to_task][i].used) { si = i; break; }
    }
    if (si < 0) return -CAP_ENOSPC;

    int pt = task;
    int ps = (int)((unsigned int)handle & 7u);

    cap_t *n = &caps[to_task][si];
    n->used = 1;
    n->gen = fresh_gen();
    n->blob = c->blob;
    n->blob_gen = c->blob_gen;
    n->rights = rights;
    n->has_parent = 1;
    n->parent_task = pt;
    n->parent_slot = ps;
    n->parent_gen = c->gen;
    return make_handle(to_task, si, n->gen);
}

typedef struct {
    int task;
    int slot;
    unsigned int gen;
} cap_id;

int cap_revoke(int task, int handle) {
    cap_t *c = resolve(task, handle);
    if (!c) return -CAP_EINVAL;

    cap_id work[CAP_TOTAL_CAPS];
    int count = 0;
    work[count].task = task;
    work[count].slot = (int)((unsigned int)handle & 7u);
    work[count].gen = c->gen;
    count++;

    for (int i = 0; i < count; i++) {
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            for (int s = 0; s < CAP_MAX_CAPS; s++) {
                cap_t *k = &caps[t][s];
                if (!k->used || !k->has_parent) continue;
                if (k->parent_task == work[i].task &&
                    k->parent_slot == work[i].slot &&
                    k->parent_gen == work[i].gen) {
                    work[count].task = t;
                    work[count].slot = s;
                    work[count].gen = k->gen;
                    count++;
                    invalidate_cap(t, s);
                }
            }
        }
    }
    return 0;
}