#include <string.h>

#include "capability.h"

/*
 * Opaque handle layout (non-negative int):
 *   bits 0..2  capability slot within the task's table (3 bits, 0..7)
 *   bits 3..5  owning task id (3 bits, 0..5)
 *   bits 6..30 per-slot generation tag
 * A handle therefore names (task, slot, generation): it is only valid for the
 * task it was issued to, and it dies as soon as the slot is recycled.
 */
#define SLOT_BITS       3
#define TASK_BITS       3
#define GEN_SHIFT       (SLOT_BITS + TASK_BITS)
#define SLOT_MASK       ((1 << SLOT_BITS) - 1)
#define TASK_MASK       ((1 << TASK_BITS) - 1)
#define ALL_RIGHTS      (CAP_READ | CAP_WRITE | CAP_GRANT)

struct cap {
    int used;
    int gen;       /* generation embedded in the issued handle */
    int uid;       /* unique, never-reused capability instance id */
    int parent;    /* uid of the cap this one was derived from, or -1 */
    int blob;      /* index into blobs[] */
    int rights;    /* CAP_READ / CAP_WRITE / CAP_GRANT bitmask */
};

struct blob {
    int used;
    int owner;                 /* owning task id */
    unsigned long size;        /* usable bytes in data[] */
    unsigned char data[CAP_BLOB_BYTES];
};

static int   task_used[CAP_MAX_TASKS];
static struct blob blobs[CAP_MAX_BLOBS];
static struct cap  caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static int   next_uid;

int cap_init(void)
{
    memset(task_used, 0, sizeof(task_used));
    memset(blobs, 0, sizeof(blobs));
    memset(caps, 0, sizeof(caps));
    next_uid = 0;
    return 0;
}

static int make_handle(int task, int slot, int gen)
{
    return (gen << GEN_SHIFT) | (task << SLOT_BITS) | slot;
}

/* Resolve a handle for `task` to its live capability, or NULL if it is bad. */
static struct cap *resolve_cap(int task, int handle)
{
    int slot, htask, gen;
    struct cap *c;

    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task])
        return NULL;
    if (handle < 0)
        return NULL;

    slot  = handle & SLOT_MASK;
    htask = (handle >> SLOT_BITS) & TASK_MASK;
    gen   = handle >> GEN_SHIFT;

    if (htask != task || slot >= CAP_MAX_CAPS)
        return NULL;

    c = &caps[task][slot];
    if (!c->used || c->gen != gen)
        return NULL;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS || !blobs[c->blob].used)
        return NULL;
    return c;
}

static struct cap *find_uid(int uid, int *out_task, int *out_slot)
{
    int t, s;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap *c = &caps[t][s];
            if (c->used && c->uid == uid) {
                if (out_task)
                    *out_task = t;
                if (out_slot)
                    *out_slot = s;
                return c;
            }
        }
    }
    return NULL;
}

/* True if `c` was derived, directly or transitively, from ancestor_uid. */
static int derived_from(const struct cap *c, int ancestor_uid)
{
    int p = c->parent;

    while (p != -1) {
        if (p == ancestor_uid)
            return 1;
        c = find_uid(p, NULL, NULL);
        if (!c)
            return 0;
        p = c->parent;
    }
    return 0;
}

/* Invalidate a slot and advance its generation so old handles never match. */
static void release_cap(int t, int s)
{
    caps[t][s].used = 0;
    caps[t][s].gen++;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_used[t]) {
            task_used[t] = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b, s;
    struct cap *c;

    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task])
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!blobs[b].used)
            break;
    }
    if (b == CAP_MAX_BLOBS)
        return -1;

    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!caps[task][s].used)
            break;
    }
    if (s == CAP_MAX_CAPS)
        return -1;

    blobs[b].used  = 1;
    blobs[b].owner = task;
    blobs[b].size  = bytes;

    c = &caps[task][s];
    c->used   = 1;
    c->uid    = next_uid++;
    c->parent = -1;
    c->blob   = b;
    c->rights = ALL_RIGHTS;

    return make_handle(task, s, c->gen);
}

int cap_blob_destroy(int task, int handle)
{
    struct cap *c = resolve_cap(task, handle);
    int b, t, s;

    if (!c)
        return -CAP_EINVAL;

    b = c->blob;
    if (blobs[b].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].used && caps[t][s].blob == b)
                release_cap(t, s);
        }
    }
    blobs[b].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct cap *c = resolve_cap(task, handle);

    if (!c)
        return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    struct cap *c = resolve_cap(task, handle);

    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    struct cap *c = resolve_cap(task, handle);
    struct blob *b;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    struct cap *c = resolve_cap(task, handle);
    struct blob *b;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(b->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct cap *c, *n;
    int s;

    /* Empty mask or undefined bits: bad argument. */
    if (rights == 0 || (rights & ~ALL_RIGHTS) != 0)
        return -CAP_EINVAL;

    c = resolve_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !task_used[to_task])
        return -CAP_EINVAL;

    /* Refusals of authority: missing GRANT, or asking for rights not held. */
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!caps[to_task][s].used)
            break;
    }
    if (s == CAP_MAX_CAPS)
        return -CAP_ENOSPC;

    n = &caps[to_task][s];
    n->used   = 1;
    n->uid    = next_uid++;
    n->parent = c->uid;
    n->blob   = c->blob;
    n->rights = rights;

    return make_handle(to_task, s, n->gen);
}

int cap_revoke(int task, int handle)
{
    struct cap *x = resolve_cap(task, handle);
    int victim_task[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int victim_slot[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int n = 0, t, s, i;

    if (!x)
        return -CAP_EINVAL;

    /*
     * Two phases: collect descendants first, then free them. Freeing during
     * the scan would break parent chains and could let transitive descendants
     * escape. The given capability x itself is never collected.
     */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap *c = &caps[t][s];
            if (c->used && c != x && derived_from(c, x->uid)) {
                victim_task[n] = t;
                victim_slot[n] = s;
                n++;
            }
        }
    }

    for (i = 0; i < n; i++)
        release_cap(victim_task[i], victim_slot[i]);

    return 0;
}
