#include <stddef.h>
#include <string.h>

#include "capability.h"

/*
 * Handle layout (opaque to callers):
 *   bits  0.. 7 : capability slot inside the owning task
 *   bits  8..11 : owning task id
 *   bits 12..27 : per-slot generation counter
 *
 * The generation counter is bumped whenever a slot is invalidated or reused,
 * so a stale handle can never be revived by later table changes.
 */

#define HANDLE_SLOT_MASK  0xFFu
#define HANDLE_TASK_SHIFT 8u
#define HANDLE_TASK_MASK  0xFu
#define HANDLE_GEN_SHIFT  12u
#define GEN_MASK          0xFFFFu

typedef struct {
    int in_use;
    unsigned int gen;
    int blob;
    unsigned int rights;
    int parent;        /* global cap index (task * CAP_MAX_CAPS + slot), -1 none */
    unsigned int parent_gen;
} cap_slot_t;

typedef struct {
    int in_use;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_slot_t;

typedef struct {
    int in_use;
    cap_slot_t caps[CAP_MAX_CAPS];
} task_slot_t;

static task_slot_t g_tasks[CAP_MAX_TASKS];
static blob_slot_t g_blobs[CAP_MAX_BLOBS];

static int make_handle(int task, int slot, unsigned int gen)
{
    return (int)((((gen & GEN_MASK) << HANDLE_GEN_SHIFT) |
                  ((unsigned int)task << HANDLE_TASK_SHIFT) |
                  ((unsigned int)slot & HANDLE_SLOT_MASK)));
}

static int global_index(int task, int slot)
{
    return task * CAP_MAX_CAPS + slot;
}

static void cap_slot_drop(cap_slot_t *c)
{
    c->in_use = 0;
    c->gen = (c->gen + 1u) & GEN_MASK;
    c->blob = -1;
    c->rights = 0;
    c->parent = -1;
    c->parent_gen = 0;
}

/*
 * Resolve a handle for a specific task. A handle minted by another task, a
 * stale handle, or a handle on a destroyed blob is a bad handle.
 */
static int cap_resolve(int task, int handle, cap_slot_t **out)
{
    unsigned int slot, owner, gen;
    cap_slot_t *c;

    if (task < 0 || task >= CAP_MAX_TASKS) return -CAP_EINVAL;
    if (!g_tasks[task].in_use) return -CAP_EINVAL;
    if (handle < 0) return -CAP_EINVAL;

    slot = (unsigned int)handle & HANDLE_SLOT_MASK;
    owner = ((unsigned int)handle >> HANDLE_TASK_SHIFT) & HANDLE_TASK_MASK;
    gen = (unsigned int)handle >> HANDLE_GEN_SHIFT;

    if (owner != (unsigned int)task) return -CAP_EINVAL;
    if (slot >= (unsigned int)CAP_MAX_CAPS) return -CAP_EINVAL;

    c = &g_tasks[task].caps[slot];
    if (!c->in_use) return -CAP_EINVAL;
    if (c->gen != gen) return -CAP_EINVAL;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS) return -CAP_EINVAL;
    if (!g_blobs[c->blob].in_use) return -CAP_EINVAL;

    *out = c;
    return 0;
}

static void blob_drop_caps(int blob)
{
    int t, s;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            cap_slot_t *c = &g_tasks[t].caps[s];
            if (c->in_use && c->blob == blob) cap_slot_drop(c);
        }
    }
}

static void revoke_descendants(int task, int slot)
{
    int pid = global_index(task, slot);
    unsigned int pgen = g_tasks[task].caps[slot].gen;
    int t, s;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            cap_slot_t *c = &g_tasks[t].caps[s];
            if (!c->in_use) continue;
            if (c->parent != pid || c->parent_gen != pgen) continue;
            revoke_descendants(t, s);
            cap_slot_drop(c);
        }
    }
}

int cap_init(void)
{
    memset(g_tasks, 0, sizeof g_tasks);
    memset(g_blobs, 0, sizeof g_blobs);
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].in_use) {
            g_tasks[t].in_use = 1;
            memset(g_tasks[t].caps, 0, sizeof g_tasks[t].caps);
            for (int s = 0; s < CAP_MAX_CAPS; s++) g_tasks[t].caps[s].blob = -1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b = -1, s = -1, i, j;
    cap_slot_t *c;

    if (task < 0 || task >= CAP_MAX_TASKS) return -1;
    if (!g_tasks[task].in_use) return -1;
    if (bytes < 1 || bytes > (unsigned long)CAP_BLOB_BYTES) return -1;

    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!g_blobs[i].in_use) { b = i; break; }
    }
    if (b < 0) return -1;

    for (j = 0; j < CAP_MAX_CAPS; j++) {
        if (!g_tasks[task].caps[j].in_use) { s = j; break; }
    }
    if (s < 0) return -1;

    g_blobs[b].in_use = 1;
    g_blobs[b].owner = task;
    g_blobs[b].size = bytes;
    memset(g_blobs[b].data, 0, sizeof g_blobs[b].data);

    c = &g_tasks[task].caps[s];
    c->in_use = 1;
    c->gen = (c->gen + 1u) & GEN_MASK;
    c->blob = b;
    c->rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    c->parent = -1;
    c->parent_gen = 0;

    return make_handle(task, s, c->gen);
}

int cap_blob_destroy(int task, int handle)
{
    cap_slot_t *c;
    int blob;

    if (cap_resolve(task, handle, &c) != 0) return -CAP_EINVAL;
    blob = c->blob;
    if (g_blobs[blob].owner != task) return -CAP_EPERM;

    blob_drop_caps(blob);
    g_blobs[blob].in_use = 0;
    g_blobs[blob].owner = -1;
    g_blobs[blob].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_slot_t *c;

    if (cap_resolve(task, handle, &c) != 0) return (unsigned long)-1;
    return g_blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_slot_t *c;

    if (cap_resolve(task, handle, &c) != 0) return -1;
    return (int)c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    cap_slot_t *c;
    blob_slot_t *b;

    if (cap_resolve(task, handle, &c) != 0) return -CAP_EINVAL;
    if (!(c->rights & CAP_READ)) return -CAP_EPERM;

    b = &g_blobs[c->blob];
    if (off > b->size) return -CAP_EFAULT;
    if (len > b->size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (dst == NULL) return -CAP_EFAULT;

    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    cap_slot_t *c;
    blob_slot_t *b;

    if (cap_resolve(task, handle, &c) != 0) return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE)) return -CAP_EPERM;

    b = &g_blobs[c->blob];
    if (off > b->size) return -CAP_EFAULT;
    if (len > b->size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (src == NULL) return -CAP_EFAULT;

    memcpy(b->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_slot_t *c;
    int s;

    if (rights == 0) return -CAP_EINVAL;
    if (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS) return -CAP_EINVAL;
    if (!g_tasks[to_task].in_use) return -CAP_EINVAL;

    if (cap_resolve(task, handle, &c) != 0) return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT)) return -CAP_EPERM;
    if (rights & ~((int)c->rights)) return -CAP_EPERM;

    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_tasks[to_task].caps[s].in_use) {
            cap_slot_t *n = &g_tasks[to_task].caps[s];
            n->in_use = 1;
            n->gen = (n->gen + 1u) & GEN_MASK;
            n->blob = c->blob;
            n->rights = (unsigned int)rights;
            n->parent = global_index(task, (int)((unsigned int)handle & HANDLE_SLOT_MASK));
            n->parent_gen = c->gen;
            return make_handle(to_task, s, n->gen);
        }
    }
    return -CAP_ENOSPC;
}

int cap_revoke(int task, int handle)
{
    cap_slot_t *c;
    int slot;

    if (cap_resolve(task, handle, &c) != 0) return -CAP_EINVAL;
    slot = (int)((unsigned int)handle & HANDLE_SLOT_MASK);
    revoke_descendants(task, slot);
    return 0;
}
