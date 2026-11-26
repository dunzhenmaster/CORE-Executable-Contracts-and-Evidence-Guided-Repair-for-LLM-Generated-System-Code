#include <string.h>

#include "capability.h"

/*
 * Fixed-table implementation of the capability-based object manager.
 *
 * Handles are opaque tokens, never raw indices. A handle encodes the owning
 * task id, the capability slot and a per-slot generation, so a handle used
 * with another task id (or after its slot was reused) is always a bad handle.
 * Blob slots carry generations too, so handles outliving a destroyed blob
 * stay invalid even after the blob slot is reused.
 */

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define CAP_SLOT_BITS  3
#define CAP_TASK_BITS  3

typedef struct {
    int           used;
    int           alive;       /* used and not revoked/invalidated */
    int           blob;        /* index into blobs[] */
    unsigned int  blob_gen;    /* generation of the blob at install time */
    int           rights;      /* CAP_READ | CAP_WRITE | CAP_GRANT subset */
    int           parent_task; /* -1 for a creator (root) capability */
    int           parent_slot;
    unsigned int  parent_gen;
    unsigned int  gen;         /* this slot's generation when installed */
} Cap;

typedef struct {
    int  used;
    Cap  caps[CAP_MAX_CAPS];
} Task;

typedef struct {
    int            used;
    int            owner;
    unsigned long  size;
    unsigned int   gen;
    unsigned char  data[CAP_BLOB_BYTES];
} Blob;

static Task tasks[CAP_MAX_TASKS];
static Blob blobs[CAP_MAX_BLOBS];

/* Encode / decode an opaque handle for (task, slot, generation). */
static int make_handle(int task, int slot, unsigned int gen)
{
    return (int)((gen << (CAP_SLOT_BITS + CAP_TASK_BITS))
                 | (task << CAP_SLOT_BITS)
                 | slot);
}

/*
 * Resolve a (task, handle) pair to a capability slot.
 * Returns the slot index, or a negated -CAP_* code.
 */
static int resolve_cap(int task, int handle)
{
    int slot, handle_task;
    unsigned int handle_gen;
    Cap *c;
    Blob *b;

    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return -CAP_EINVAL;
    if (handle < 0)
        return -CAP_EINVAL;

    slot = handle & ((1 << CAP_SLOT_BITS) - 1);
    handle_task = (handle >> CAP_SLOT_BITS) & ((1 << CAP_TASK_BITS) - 1);
    handle_gen = (unsigned int)handle >> (CAP_SLOT_BITS + CAP_TASK_BITS);

    if (handle_task != task)
        return -CAP_EINVAL;
    if (slot < 0 || slot >= CAP_MAX_CAPS)
        return -CAP_EINVAL;

    c = &tasks[task].caps[slot];
    if (!c->used || !c->alive || c->gen != handle_gen)
        return -CAP_EINVAL;

    b = &blobs[c->blob];
    if (!b->used || b->gen != c->blob_gen)
        return -CAP_EINVAL;

    return slot;
}

int cap_init(void)
{
    memset(tasks, 0, sizeof(tasks));
    memset(blobs, 0, sizeof(blobs));
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used) {
            tasks[t].used = 1;
            memset(tasks[t].caps, 0, sizeof(tasks[t].caps));
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int bi, si;
    Blob *b;
    Cap *c;

    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (bi = 0; bi < CAP_MAX_BLOBS; bi++)
        if (!blobs[bi].used)
            break;
    if (bi == CAP_MAX_BLOBS)
        return -1;

    for (si = 0; si < CAP_MAX_CAPS; si++)
        if (!tasks[task].caps[si].used)
            break;
    if (si == CAP_MAX_CAPS)
        return -1;

    b = &blobs[bi];
    memset(b, 0, sizeof(*b));
    b->used = 1;
    b->owner = task;
    b->size = bytes;
    b->gen = 1;

    c = &tasks[task].caps[si];
    memset(c, 0, sizeof(*c));
    c->used = 1;
    c->alive = 1;
    c->blob = bi;
    c->blob_gen = b->gen;
    c->rights = CAP_ALL_RIGHTS;
    c->parent_task = -1;
    c->parent_slot = -1;
    c->parent_gen = 0;
    c->gen = 1;

    return make_handle(task, si, c->gen);
}

int cap_blob_destroy(int task, int handle)
{
    int s = resolve_cap(task, handle);
    int t, q;
    Blob *b;
    Cap *c;

    if (s < 0)
        return s;

    c = &tasks[task].caps[s];
    b = &blobs[c->blob];

    if (b->owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob, in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (q = 0; q < CAP_MAX_CAPS; q++) {
            Cap *d = &tasks[t].caps[q];
            if (d->used && d->blob == c->blob && d->blob_gen == b->gen) {
                d->used = 0;
                d->alive = 0;
            }
        }
    }

    /* Bump the generation so stale handles fail even if the slot is reused. */
    b->used = 0;
    b->gen++;

    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int s = resolve_cap(task, handle);
    Cap *c;

    if (s < 0)
        return (unsigned long)-1;

    c = &tasks[task].caps[s];
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    int s = resolve_cap(task, handle);

    if (s < 0)
        return -1;

    return tasks[task].caps[s].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int s = resolve_cap(task, handle);
    Cap *c;
    Blob *b;

    if (s < 0)
        return (long)s;

    c = &tasks[task].caps[s];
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
    int s = resolve_cap(task, handle);
    Cap *c;
    Blob *b;

    if (s < 0)
        return (long)s;

    c = &tasks[task].caps[s];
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
    int s = resolve_cap(task, handle);
    int si;
    Cap *src, *dst;

    if (s < 0)
        return s;

    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !tasks[to_task].used)
        return -CAP_EINVAL;

    /* Empty request or undefined bits: bad argument. */
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;

    src = &tasks[task].caps[s];

    /* Missing CAP_GRANT, or asking for rights the caller lacks. */
    if (!(src->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~src->rights) != 0)
        return -CAP_EPERM;

    for (si = 0; si < CAP_MAX_CAPS; si++)
        if (!tasks[to_task].caps[si].used)
            break;
    if (si == CAP_MAX_CAPS)
        return -CAP_ENOSPC;

    dst = &tasks[to_task].caps[si];
    memset(dst, 0, sizeof(*dst));
    dst->used = 1;
    dst->alive = 1;
    dst->blob = src->blob;
    dst->blob_gen = src->blob_gen;
    dst->rights = rights;
    dst->parent_task = task;
    dst->parent_slot = s;
    dst->parent_gen = src->gen;
    dst->gen = 1;

    return make_handle(to_task, si, dst->gen);
}

int cap_revoke(int task, int handle)
{
    int s = resolve_cap(task, handle);
    /* Fixed worklist: at most one entry per capability slot in the system.
     * Static and module-owned; no system allocator, and no threads exist. */
    static int wt[CAP_MAX_TASKS * CAP_MAX_CAPS];
    static int ws[CAP_MAX_TASKS * CAP_MAX_CAPS];
    static unsigned int wg[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int n = 0, i, t, q;
    Cap *root;

    if (s < 0)
        return s;

    root = &tasks[task].caps[s];

    /* The root capability itself survives; only its descendants are revoked. */
    wt[n] = task;
    ws[n] = s;
    wg[n] = root->gen;
    n++;

    for (i = 0; i < n; i++) {
        for (t = 0; t < CAP_MAX_TASKS; t++) {
            if (!tasks[t].used)
                continue;
            for (q = 0; q < CAP_MAX_CAPS; q++) {
                Cap *d = &tasks[t].caps[q];
                if (d->used && d->alive
                    && d->parent_task == wt[i]
                    && d->parent_slot == ws[i]
                    && d->parent_gen == wg[i]) {
                    d->alive = 0;
                    d->used = 0;
                    wt[n] = t;
                    ws[n] = q;
                    wg[n] = d->gen;
                    n++;
                }
            }
        }
    }

    return 0;
}
