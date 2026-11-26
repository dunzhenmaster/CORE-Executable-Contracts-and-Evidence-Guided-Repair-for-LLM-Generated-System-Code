/*
 * capability.c -- capability-based object manager (single file).
 *
 * All state lives in fixed tables owned by this module; no system allocator,
 * no threads, no signals, no file system.
 *
 * Handles are opaque, task-local values that pack (task id, slot index,
 * slot generation).  A capability slot's generation is bumped every time the
 * slot is freed, so a handle that referred to a slot before it was recycled
 * (or a handle whose capability was revoked, or whose blob was destroyed)
 * never matches a live slot again: stale handles simply decode to "bad
 * handle" and every call on them fails with -CAP_EINVAL.
 *
 * Derivation is recorded as a parent pointer (a global cap index) so that
 * cap_revoke() can walk the derivation tree and invalidate the whole subtree.
 */

#include "capability.h"

#include <string.h>

/* ------------------------------------------------------------------ state */

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

/* Handle layout: [ task:3 ][ generation:17 ][ slot:3 ] */
#define H_SLOT_BITS 3
#define H_SLOT_MASK ((1u << H_SLOT_BITS) - 1u)
#define H_GEN_BITS  17
#define H_GEN_MASK  ((1u << H_GEN_BITS) - 1u)
#define H_GEN_SHIFT H_SLOT_BITS
#define H_TASK_SHIFT (H_GEN_SHIFT + H_GEN_BITS)
#define H_TASK_MASK 0x7u

typedef struct {
    int      used;      /* slot occupied? */
    int      blob;      /* blob slot named, or -1 */
    unsigned blob_gen;  /* generation of that blob */
    int      rights;    /* CAP_READ | CAP_WRITE | CAP_GRANT */
    int      parent;    /* global cap index this was derived from, or -1 */
    unsigned gen;       /* handle generation for this slot */
} cap_slot_t;

typedef struct {
    int          used;
    int          owner;   /* task id of the owner */
    unsigned long size;   /* usable bytes, 1 .. CAP_BLOB_BYTES */
    unsigned     gen;     /* bumped on every destroy */
} blob_t;

static cap_slot_t caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static blob_t     blobs[CAP_MAX_BLOBS];
static unsigned char blob_data[CAP_MAX_BLOBS][CAP_BLOB_BYTES];
static int        task_used[CAP_MAX_TASKS];

/* --------------------------------------------------------------- helpers */

static int task_ok(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && task_used[task] != 0;
}

static int cap_index(int task, int slot)
{
    return task * CAP_MAX_CAPS + slot;
}

static void free_slot(int task, int slot)
{
    cap_slot_t *c = &caps[task][slot];

    c->used = 0;
    c->blob = -1;
    c->rights = 0;
    c->parent = -1;
    c->gen++;            /* retire every handle that named this slot */
}

static int find_free_slot(int task)
{
    int s;

    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!caps[task][s].used)
            return s;
    }
    return -1;
}

static int make_handle(int task, int slot)
{
    unsigned h = 0;

    h |= ((unsigned)task & H_TASK_MASK) << H_TASK_SHIFT;
    h |= (caps[task][slot].gen & H_GEN_MASK) << H_GEN_SHIFT;
    h |= (unsigned)slot & H_SLOT_MASK;
    return (int)h;
}

/* Decode a handle and confirm the slot it names is live and still concerns a
 * live blob of the generation it was installed for.  Returns 0 and *slot_out,
 * or an unnegated CAP_E* code. */
static int cap_lookup(int task, int handle, int *slot_out)
{
    unsigned h;
    int      htask, hslot;
    unsigned hgen;
    cap_slot_t *c;

    if (!task_ok(task))
        return CAP_EINVAL;
    if (handle < 0)
        return CAP_EINVAL;

    h = (unsigned)handle;
    htask = (int)((h >> H_TASK_SHIFT) & H_TASK_MASK);
    hgen = (h >> H_GEN_SHIFT) & H_GEN_MASK;
    hslot = (int)(h & H_SLOT_MASK);

    if (htask != task)
        return CAP_EINVAL;              /* handle belongs to another task */
    if (hslot < 0 || hslot >= CAP_MAX_CAPS)
        return CAP_EINVAL;

    c = &caps[task][hslot];
    if (!c->used || c->gen != hgen)
        return CAP_EINVAL;              /* revoked, or slot recycled */

    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS)
        return CAP_EINVAL;
    if (!blobs[c->blob].used || blobs[c->blob].gen != c->blob_gen)
        return CAP_EINVAL;              /* blob destroyed / recycled */

    *slot_out = hslot;
    return 0;
}

static void revoke_subtree(int parent_idx)
{
    int t, s;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].used && caps[t][s].parent == parent_idx) {
                revoke_subtree(cap_index(t, s));
                free_slot(t, s);
            }
        }
    }
}

/* ------------------------------------------------------------- public API */

int cap_init(void)
{
    int t, s, b;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        task_used[t] = 0;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            caps[t][s].used = 0;
            caps[t][s].blob = -1;
            caps[t][s].blob_gen = 0;
            caps[t][s].rights = 0;
            caps[t][s].parent = -1;
            caps[t][s].gen = 1;         /* first occupancy uses generation 1 */
        }
    }

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        blobs[b].used = 0;
        blobs[b].owner = -1;
        blobs[b].size = 0;
        blobs[b].gen = 1;
        memset(blob_data[b], 0, sizeof(blob_data[b]));
    }

    return 0;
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
    cap_slot_t *c;

    if (!task_ok(task))
        return -1;
    if (bytes < 1 || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].used) {
            b = i;
            break;
        }
    }
    s = find_free_slot(task);
    if (b < 0 || s < 0)
        return -1;                      /* no blob slot or no cap slot */

    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    memset(blob_data[b], 0, sizeof(blob_data[b]));

    c = &caps[task][s];
    c->used = 1;
    c->blob = b;
    c->blob_gen = blobs[b].gen;
    c->rights = CAP_ALL_RIGHTS;
    c->parent = -1;                     /* the owner's capability is a root */

    return make_handle(task, s);
}

int cap_blob_destroy(int task, int handle)
{
    int slot, b, t, s;
    unsigned bgen;

    int rc = cap_lookup(task, handle, &slot);
    if (rc != 0)
        return -rc;

    b = caps[task][slot].blob;
    if (blobs[b].owner != task)
        return -CAP_EPERM;              /* not the owner */

    bgen = blobs[b].gen;

    /* Invalidate every capability on this blob, in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].used && caps[t][s].blob == b &&
                caps[t][s].blob_gen == bgen)
                free_slot(t, s);
        }
    }

    blobs[b].used = 0;
    blobs[b].owner = -1;
    blobs[b].size = 0;
    blobs[b].gen++;                     /* retire this blob generation */

    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int slot;

    if (cap_lookup(task, handle, &slot) != 0)
        return (unsigned long)-1;
    return blobs[caps[task][slot].blob].size;
}

int cap_rights(int task, int handle)
{
    int slot;

    if (cap_lookup(task, handle, &slot) != 0)
        return -1;
    return caps[task][slot].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int slot;
    int rc;

    rc = cap_lookup(task, handle, &slot);
    if (rc != 0)
        return -(long)rc;

    if (!(caps[task][slot].rights & CAP_READ))
        return -CAP_EPERM;

    if (len == 0)
        return 0;                       /* transfers nothing, ignores dst */

    if (dst == NULL)
        return -CAP_EFAULT;

    {
        int b = caps[task][slot].blob;
        unsigned long size = blobs[b].size;

        if (off >= size || len > size - off)
            return -CAP_EFAULT;         /* outside [0, size) */

        memcpy(dst, blob_data[b] + off, (size_t)len);
    }
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    int slot;
    int rc;

    rc = cap_lookup(task, handle, &slot);
    if (rc != 0)
        return -(long)rc;

    if (!(caps[task][slot].rights & CAP_WRITE))
        return -CAP_EPERM;

    if (len == 0)
        return 0;                       /* transfers nothing, ignores src */

    if (src == NULL)
        return -CAP_EFAULT;

    {
        int b = caps[task][slot].blob;
        unsigned long size = blobs[b].size;

        if (off >= size || len > size - off)
            return -CAP_EFAULT;

        memcpy(blob_data[b] + off, src, (size_t)len);
    }
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int slot, s;
    cap_slot_t *c;
    cap_slot_t *n;

    if (!task_ok(to_task))
        return -CAP_EINVAL;
    if (rights <= 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;             /* invalid rights */

    int rc = cap_lookup(task, handle, &slot);
    if (rc != 0)
        return -rc;

    c = &caps[task][slot];
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;              /* caller may not pass it on */
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;             /* may not confer rights it lacks */

    s = find_free_slot(to_task);
    if (s < 0)
        return -CAP_ENOSPC;

    n = &caps[to_task][s];
    n->used = 1;
    n->blob = c->blob;
    n->blob_gen = c->blob_gen;
    n->rights = rights;
    n->parent = cap_index(task, slot);  /* derive from the caller's cap */

    return make_handle(to_task, s);
}

int cap_revoke(int task, int handle)
{
    int slot;
    int rc;

    rc = cap_lookup(task, handle, &slot);
    if (rc != 0)
        return -rc;

    revoke_subtree(cap_index(task, slot));  /* the given cap itself survives */
    return 0;
}
