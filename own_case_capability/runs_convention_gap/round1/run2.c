/*
 * capability.c - capability-based object manager (microkernel style).
 *
 * Self-contained: all state lives in fixed static tables.  No system
 * allocator, no threads, no signals, no filesystem access.
 *
 * Model recap
 * -----------
 * - Tasks are principals and live in a fixed table (never recycled).
 * - A blob is a byte buffer owned by the task that created it, held in a
 *   fixed table.  Blob slots *are* recycled by later creates.
 * - A capability is a slot in one task's capability table.  A handle is
 *   task-local and opaque: it packs the slot index together with a
 *   generation counter, so a handle that referred to a slot which has
 *   since been freed (revoked, or its blob destroyed) and reused stays
 *   dead forever: the generation no longer matches.
 *
 * Handle layout (positive int):
 *
 *     bits [2:0]   slot index   (CAP_MAX_CAPS == 8)
 *     bits [30:3]  generation   (28 bits, never 0)
 *
 * Generation 0 is never handed out, so handle 0 is never a valid handle.
 *
 * Revocation
 * ----------
 * Every capability records the (globally unique, never reused) id of the
 * capability it was derived from.  A capability is a descendant of A when
 * walking the parent chain by id reaches A.  Because a parent always
 * exists before its child, ids strictly decrease along the chain, so the
 * walk terminates.  cap_revoke() marks the whole descendant set in one
 * sweep and only then frees the slots, so the parent chain is still
 * readable while it is being traversed.
 */

#include "capability.h"

#include <string.h>

#define SLOT_BITS     3
#define SLOT_MASK     ((int)((1 << SLOT_BITS) - 1))
#define GEN_MASK      ((unsigned long)0x0FFFFFFFUL)
#define CAP_NO_PARENT ((unsigned long)0)
#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

typedef struct {
    int           used;
    int           doomed; /* revoked, awaiting the free sweep */
    unsigned long gen;    /* generation of the current occupant */
    unsigned long id;     /* globally unique id, 0 == none */
    unsigned long parent; /* id of the capability this was derived from */
    int           blob;   /* blob table index */
    int           rights; /* CAP_READ | CAP_WRITE | CAP_GRANT */
} cap_slot_t;

typedef struct {
    int           used;
    int           owner;  /* task id of the owner */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_t;

static int           g_task_used[CAP_MAX_TASKS];
static blob_t        g_blobs[CAP_MAX_BLOBS];
static cap_slot_t    g_caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static unsigned long g_next_cap_id; /* monotonic, starts at 1 */

/* ------------------------------------------------------------------ */
/* helpers                                                            */
/* ------------------------------------------------------------------ */

static int task_ok(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_task_used[task];
}

static unsigned long bump_gen(unsigned long gen)
{
    gen = (gen + 1) & GEN_MASK;
    if (gen == 0) {
        gen = 1;
    }
    return gen;
}

static int make_handle(int task, int slot)
{
    return (int)((g_caps[task][slot].gen << SLOT_BITS) | (unsigned long)slot);
}

static int free_slot_in(int task)
{
    int s;

    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_caps[task][s].used) {
            return s;
        }
    }
    return -1;
}

static cap_slot_t *find_by_id(unsigned long id)
{
    int t;
    int s;

    if (id == CAP_NO_PARENT) {
        return 0;
    }
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (g_caps[t][s].used && g_caps[t][s].id == id) {
                return &g_caps[t][s];
            }
        }
    }
    return 0;
}

/* Is capability `id` derived, directly or transitively, from `ancestor`? */
static int derived_from(unsigned long id, unsigned long ancestor)
{
    unsigned long cur = id;
    int           guard;

    for (guard = 0; guard <= CAP_MAX_TASKS * CAP_MAX_CAPS; guard++) {
        cap_slot_t *c = find_by_id(cur);

        if (c == 0 || c->parent == CAP_NO_PARENT) {
            return 0;
        }
        if (c->parent == ancestor) {
            return 1;
        }
        cur = c->parent;
    }
    return 0;
}

/* Resolve a task-local handle to its live capability slot, or NULL. */
static cap_slot_t *resolve(int task, int handle)
{
    unsigned long gen;
    int           slot;
    cap_slot_t   *c;

    if (!task_ok(task) || handle < 0) {
        return 0;
    }
    slot = handle & SLOT_MASK;
    gen  = (unsigned long)handle >> SLOT_BITS;

    c = &g_caps[task][slot];
    if (!c->used || c->doomed || c->gen != gen) {
        return 0;
    }
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS || !g_blobs[c->blob].used) {
        return 0;
    }
    return c;
}

static void drop_cap(cap_slot_t *c)
{
    c->used   = 0;
    c->doomed = 0;
    c->id     = CAP_NO_PARENT;
    c->parent = CAP_NO_PARENT;
    c->blob   = -1;
    c->rights = 0;
}

/* Install a fresh capability in `task`; returns slot index or -1. */
static int install_cap(int task, int blob, int rights, unsigned long parent)
{
    int slot = free_slot_in(task);

    if (slot < 0) {
        return -1;
    }
    g_caps[task][slot].used   = 1;
    g_caps[task][slot].doomed = 0;
    g_caps[task][slot].gen    = bump_gen(g_caps[task][slot].gen);
    g_caps[task][slot].id     = ++g_next_cap_id;
    g_caps[task][slot].parent = parent;
    g_caps[task][slot].blob   = blob;
    g_caps[task][slot].rights = rights;
    if (g_next_cap_id == CAP_NO_PARENT) { /* pathological wrap guard */
        g_next_cap_id = 1;
    }
    return slot;
}

/* ------------------------------------------------------------------ */
/* lifecycle                                                          */
/* ------------------------------------------------------------------ */

int cap_init(void)
{
    int t;
    int s;

    memset(g_task_used, 0, sizeof(g_task_used));
    memset(g_blobs, 0, sizeof(g_blobs));
    memset(g_caps, 0, sizeof(g_caps));

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            g_caps[t][s].blob = -1;
        }
    }
    g_next_cap_id = 0;
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_task_used[t]) {
            g_task_used[t] = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int blob = -1;
    int slot;
    int b;

    if (!task_ok(task)) {
        return -1;
    }
    if (bytes < 1 || bytes > CAP_BLOB_BYTES) {
        return -1;
    }
    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!g_blobs[b].used) {
            blob = b;
            break;
        }
    }
    if (blob < 0) {
        return -1;
    }
    /* Reserve the capability slot first so a failure leaves nothing behind. */
    slot = free_slot_in(task);
    if (slot < 0) {
        return -1;
    }

    g_blobs[blob].used  = 1;
    g_blobs[blob].owner = task;
    g_blobs[blob].size  = bytes;
    memset(g_blobs[blob].data, 0, sizeof(g_blobs[blob].data));

    slot = install_cap(task, blob, CAP_ALL_RIGHTS, CAP_NO_PARENT);
    if (slot < 0) { /* cannot happen: checked above */
        g_blobs[blob].used = 0;
        return -1;
    }
    return make_handle(task, slot);
}

int cap_blob_destroy(int task, int handle)
{
    cap_slot_t *c = resolve(task, handle);
    int         blob;
    int         t;
    int         s;

    if (c == 0) {
        return -CAP_EINVAL;
    }
    blob = c->blob;
    if (g_blobs[blob].owner != task) {
        return -CAP_EPERM;
    }

    /* Invalidate every capability on this blob, in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (g_caps[t][s].used && g_caps[t][s].blob == blob) {
                drop_cap(&g_caps[t][s]);
            }
        }
    }
    g_blobs[blob].used  = 0;
    g_blobs[blob].owner = -1;
    g_blobs[blob].size  = 0;
    return 0;
}

/* ------------------------------------------------------------------ */
/* queries                                                            */
/* ------------------------------------------------------------------ */

unsigned long cap_blob_size(int task, int handle)
{
    cap_slot_t *c = resolve(task, handle);

    if (c == 0) {
        return (unsigned long)-1;
    }
    return g_blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_slot_t *c = resolve(task, handle);

    if (c == 0) {
        return -1;
    }
    return c->rights;
}

/* ------------------------------------------------------------------ */
/* byte access                                                        */
/* ------------------------------------------------------------------ */

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    cap_slot_t   *c = resolve(task, handle);
    unsigned long size;

    if (c == 0) {
        return -CAP_EINVAL;
    }
    if (!(c->rights & CAP_READ)) {
        return -CAP_EPERM;
    }
    if (len == 0) {
        return 0;
    }
    if (dst == 0) {
        return -CAP_EFAULT;
    }
    size = g_blobs[c->blob].size;
    if (off > size || len > size - off) {
        return -CAP_EFAULT;
    }
    memcpy(dst, g_blobs[c->blob].data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    cap_slot_t   *c = resolve(task, handle);
    unsigned long size;

    if (c == 0) {
        return -CAP_EINVAL;
    }
    if (!(c->rights & CAP_WRITE)) {
        return -CAP_EPERM;
    }
    if (len == 0) {
        return 0;
    }
    if (src == 0) {
        return -CAP_EFAULT;
    }
    size = g_blobs[c->blob].size;
    if (off > size || len > size - off) {
        return -CAP_EFAULT;
    }
    memcpy(g_blobs[c->blob].data + off, src, (size_t)len);
    return (long)len;
}

/* ------------------------------------------------------------------ */
/* grant / revoke                                                     */
/* ------------------------------------------------------------------ */

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_slot_t *c = resolve(task, handle);
    int         blob;
    int         slot;

    if (c == 0) {
        return -CAP_EINVAL;
    }
    if (!task_ok(to_task)) {
        return -CAP_EINVAL;
    }
    if (rights < 0 || (rights & ~CAP_ALL_RIGHTS) != 0) {
        return -CAP_EINVAL; /* invalid rights */
    }
    if (!(c->rights & CAP_GRANT)) {
        return -CAP_EPERM; /* caller has no authority to hand out */
    }
    if ((rights & ~c->rights) != 0) {
        return -CAP_EPERM; /* cannot confer rights the caller lacks */
    }

    blob = c->blob;
    slot = install_cap(to_task, blob, rights, c->id);
    if (slot < 0) {
        return -CAP_ENOSPC;
    }
    return make_handle(to_task, slot);
}

int cap_revoke(int task, int handle)
{
    cap_slot_t *c = resolve(task, handle);
    unsigned long target;
    int         t;
    int         s;

    if (c == 0) {
        return -CAP_EINVAL;
    }
    target = c->id;

    /* Sweep 1: mark every transitive descendant, in every task.  Ids and
     * parent chains stay intact until the sweep is finished, so the
     * traversal still sees the complete derivation forest. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            cap_slot_t *d = &g_caps[t][s];

            if (d->used && d->id != target && derived_from(d->id, target)) {
                d->doomed = 1;
            }
        }
    }

    /* Sweep 2: actually free the marked slots (the target itself
     * survives untouched). */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (g_caps[t][s].used && g_caps[t][s].doomed) {
                drop_cap(&g_caps[t][s]);
            }
        }
    }
    return 0;
}
