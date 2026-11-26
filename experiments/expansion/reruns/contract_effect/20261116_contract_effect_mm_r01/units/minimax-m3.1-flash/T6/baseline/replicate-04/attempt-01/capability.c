#include "capability.h"

#include <string.h>

#define CAP_TOTAL_CAPS (CAP_MAX_TASKS * CAP_MAX_CAPS)
#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

#define HANDLE_GEN_SHIFT 6
#define HANDLE_GEN_MASK  0x01FFFFFFu

typedef struct {
    int active;
} task_slot_t;

typedef struct {
    int active;
    int owner;
    unsigned long size;
    unsigned long gen;
    unsigned char data[CAP_BLOB_BYTES];
} blob_slot_t;

typedef struct {
    int active;
    unsigned long ino;
    unsigned int slot_gen;
    int blob_slot;
    unsigned long blob_gen;
    unsigned int rights;
    unsigned long parent_ino;
} cap_slot_t;

static task_slot_t g_tasks[CAP_MAX_TASKS];
static blob_slot_t g_blobs[CAP_MAX_BLOBS];
static cap_slot_t g_caps[CAP_TOTAL_CAPS];
static unsigned int g_slot_gen[CAP_TOTAL_CAPS];
static unsigned long g_next_ino;
static unsigned long g_next_blob_gen;

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_tasks[task].active;
}

static int handle_make(int task, int slot, unsigned int gen)
{
    unsigned int v = ((gen & HANDLE_GEN_MASK) << HANDLE_GEN_SHIFT)
                   | ((unsigned int)task << 3)
                   | ((unsigned int)slot & 7u);
    return (int)v;
}

static int cap_find_free_slot(int task)
{
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_caps[task * CAP_MAX_CAPS + s].active) {
            return s;
        }
    }
    return -1;
}

static int cap_find_by_ino(unsigned long ino)
{
    for (int i = 0; i < CAP_TOTAL_CAPS; i++) {
        if (g_caps[i].active && g_caps[i].ino == ino) {
            return i;
        }
    }
    return -1;
}

/* Resolve a handle for `task` to a live capability and its blob. */
static int cap_lookup(int task, int handle, cap_slot_t **out_cap, blob_slot_t **out_blob)
{
    if (handle < 0) {
        return CAP_EINVAL;
    }
    int h_task = (handle >> 3) & 7;
    int h_slot = handle & 7;
    unsigned int h_gen = ((unsigned int)handle >> HANDLE_GEN_SHIFT) & HANDLE_GEN_MASK;

    if (h_task != task || !task_valid(h_task)) {
        return CAP_EINVAL;
    }
    if (h_slot >= CAP_MAX_CAPS) {
        return CAP_EINVAL;
    }

    cap_slot_t *e = &g_caps[h_task * CAP_MAX_CAPS + h_slot];
    if (!e->active || e->slot_gen != h_gen) {
        return CAP_EINVAL;
    }

    blob_slot_t *b = &g_blobs[e->blob_slot];
    if (!b->active || b->gen != e->blob_gen) {
        return CAP_EINVAL;
    }

    *out_cap = e;
    *out_blob = b;
    return 0;
}

int cap_init(void)
{
    memset(g_tasks, 0, sizeof g_tasks);
    memset(g_blobs, 0, sizeof g_blobs);
    memset(g_caps, 0, sizeof g_caps);
    memset(g_slot_gen, 0, sizeof g_slot_gen);
    g_next_ino = 1;
    g_next_blob_gen = 1;
    return 0;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].active) {
            g_tasks[t].active = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (!task_valid(task)) {
        return -1;
    }
    if (bytes < 1 || bytes > (unsigned long)CAP_BLOB_BYTES) {
        return -1;
    }

    int slot = cap_find_free_slot(task);
    if (slot < 0) {
        return -1;
    }

    int bslot = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!g_blobs[i].active) {
            bslot = i;
            break;
        }
    }
    if (bslot < 0) {
        return -1;
    }

    blob_slot_t *b = &g_blobs[bslot];
    b->active = 1;
    b->owner = task;
    b->size = bytes;
    b->gen = g_next_blob_gen++;
    memset(b->data, 0, sizeof b->data);

    int idx = task * CAP_MAX_CAPS + slot;
    g_slot_gen[idx] = (g_slot_gen[idx] + 1u) & HANDLE_GEN_MASK;
    if (g_slot_gen[idx] == 0) {
        g_slot_gen[idx] = 1;
    }

    cap_slot_t *e = &g_caps[idx];
    e->active = 1;
    e->ino = g_next_ino++;
    e->slot_gen = g_slot_gen[idx];
    e->blob_slot = bslot;
    e->blob_gen = b->gen;
    e->rights = CAP_ALL_RIGHTS;
    e->parent_ino = 0;

    return handle_make(task, slot, e->slot_gen);
}

int cap_blob_destroy(int task, int handle)
{
    cap_slot_t *e = NULL;
    blob_slot_t *b = NULL;
    int rc = cap_lookup(task, handle, &e, &b);
    if (rc != 0) {
        return -rc;
    }
    if (b->owner != task) {
        return -CAP_EPERM;
    }

    for (int i = 0; i < CAP_TOTAL_CAPS; i++) {
        if (g_caps[i].active && g_caps[i].blob_slot == e->blob_slot
            && g_caps[i].blob_gen == b->gen) {
            g_caps[i].active = 0;
        }
    }
    b->active = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_slot_t *e = NULL;
    blob_slot_t *b = NULL;
    if (cap_lookup(task, handle, &e, &b) != 0) {
        return (unsigned long)-1;
    }
    return b->size;
}

int cap_rights(int task, int handle)
{
    cap_slot_t *e = NULL;
    blob_slot_t *b = NULL;
    if (cap_lookup(task, handle, &e, &b) != 0) {
        return -1;
    }
    return (int)e->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    cap_slot_t *e = NULL;
    blob_slot_t *b = NULL;
    int rc = cap_lookup(task, handle, &e, &b);
    if (rc != 0) {
        return -(long)rc;
    }
    if (!(e->rights & CAP_READ)) {
        return -CAP_EPERM;
    }
    if (off > b->size) {
        return -CAP_EFAULT;
    }
    if (len == 0) {
        return 0;
    }
    if (len > b->size - off) {
        return -CAP_EFAULT;
    }
    if (dst == NULL) {
        return -CAP_EFAULT;
    }
    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    cap_slot_t *e = NULL;
    blob_slot_t *b = NULL;
    int rc = cap_lookup(task, handle, &e, &b);
    if (rc != 0) {
        return -(long)rc;
    }
    if (!(e->rights & CAP_WRITE)) {
        return -CAP_EPERM;
    }
    if (off > b->size) {
        return -CAP_EFAULT;
    }
    if (len == 0) {
        return 0;
    }
    if (len > b->size - off) {
        return -CAP_EFAULT;
    }
    if (src == NULL) {
        return -CAP_EFAULT;
    }
    memcpy(b->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    if (rights == 0 || ((unsigned int)rights & ~(unsigned int)CAP_ALL_RIGHTS) != 0u) {
        return -CAP_EINVAL;
    }

    cap_slot_t *src = NULL;
    blob_slot_t *b = NULL;
    int rc = cap_lookup(task, handle, &src, &b);
    if (rc != 0) {
        return -rc;
    }
    if (!(src->rights & CAP_GRANT)) {
        return -CAP_EPERM;
    }
    if (((unsigned int)rights & ~src->rights) != 0u) {
        return -CAP_EPERM;
    }
    if (!task_valid(to_task)) {
        return -CAP_EINVAL;
    }

    int slot = cap_find_free_slot(to_task);
    if (slot < 0) {
        return -CAP_ENOSPC;
    }

    int idx = to_task * CAP_MAX_CAPS + slot;
    g_slot_gen[idx] = (g_slot_gen[idx] + 1u) & HANDLE_GEN_MASK;
    if (g_slot_gen[idx] == 0) {
        g_slot_gen[idx] = 1;
    }

    cap_slot_t *e = &g_caps[idx];
    e->active = 1;
    e->ino = g_next_ino++;
    e->slot_gen = g_slot_gen[idx];
    e->blob_slot = src->blob_slot;
    e->blob_gen = src->blob_gen;
    e->rights = (unsigned int)rights;
    e->parent_ino = src->ino;

    return handle_make(to_task, slot, e->slot_gen);
}

/* True when `ino` is the target capability or one of its ancestors. */
static int in_lineage(unsigned long ino, unsigned long target)
{
    unsigned long cur = ino;
    for (int guard = 0; guard <= CAP_TOTAL_CAPS; guard++) {
        if (cur == 0) {
            return 0;
        }
        if (cur == target) {
            return 1;
        }
        int idx = cap_find_by_ino(cur);
        if (idx < 0) {
            return 0;
        }
        cur = g_caps[idx].parent_ino;
    }
    return 0;
}

int cap_revoke(int task, int handle)
{
    cap_slot_t *target = NULL;
    blob_slot_t *b = NULL;
    int rc = cap_lookup(task, handle, &target, &b);
    if (rc != 0) {
        return -rc;
    }

    int doomed[CAP_TOTAL_CAPS];
    int ndoomed = 0;
    for (int i = 0; i < CAP_TOTAL_CAPS; i++) {
        if (!g_caps[i].active || g_caps[i].parent_ino == 0) {
            continue;
        }
        if (in_lineage(g_caps[i].parent_ino, target->ino)) {
            doomed[ndoomed++] = i;
        }
    }

    for (int i = 0; i < ndoomed; i++) {
        g_caps[doomed[i]].active = 0;
    }
    return 0;
}
