/*
 * Capability-based object manager (microkernel style).
 *
 * Design notes
 * ------------
 * All state lives in fixed statics owned by this translation unit; there is no
 * dynamic allocation, no threads and no signals.
 *
 * A handle is an opaque integer that packs three things:
 *
 *      handle = (generation << 6) | (task << 3) | slot
 *
 * - `slot` is the index into that task's capability table (CAP_MAX_CAPS <= 8),
 * - `task` binds the handle to the task it was issued to, so passing another
 *   task id makes it a bad handle even if that other task happens to hold a
 *   capability in the same slot,
 * - `generation` is a globally unique, monotonically increasing stamp taken
 *   from a 24-bit rolling counter. Every time a slot is (re)used or invalidated
 *   it receives a fresh generation, so a stale, revoked or invalidated handle
 *   can never match a live slot again -- not even after the slot is recycled by
 *   a later cap_blob_create()/cap_grant().
 *
 * Derivation is recorded with a parent link (task, slot, generation of the
 * parent at derivation time). Revocation is a worklist-driven cascade over
 * those links; matching on the parent's generation prevents a recycled slot
 * from being mistaken for an ancestor.
 */

#include "capability.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Types                                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    int      alive;       /* 1 while this slot holds a live capability */
    unsigned gen;         /* generation stamp of the current occupant */
    int      blob;        /* blob slot index this capability designates */
    unsigned blob_gen;    /* blob generation at install time */
    int      rights;      /* CAP_READ | CAP_WRITE | CAP_GRANT */
    int      parent_task; /* derivation parent's task, -1 if none */
    int      parent_slot; /* derivation parent's slot */
    unsigned parent_gen;  /* derivation parent's generation */
} cap_slot_t;

typedef struct {
    int           alive;
    unsigned      gen;
    int           owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_slot_t;

/* ------------------------------------------------------------------ */
/* Module state                                                        */
/* ------------------------------------------------------------------ */

static int         task_alive[CAP_MAX_TASKS];
static cap_slot_t  caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static blob_slot_t blobs[CAP_MAX_BLOBS];

/*
 * Rolling 24-bit generation source. It is deliberately NOT reset by cap_init()
 * so that handles issued before a reset can never be revived by a later
 * allocation that happens to land in the same slot.
 */
static unsigned gen_next = 1;

#define GEN_MASK 0xFFFFFFu

static unsigned fresh_gen(void) {
    unsigned g = gen_next;
    gen_next = (gen_next + 1u) & GEN_MASK;
    if (gen_next == 0u) gen_next = 1u;
    return g;
}

/* ------------------------------------------------------------------ */
/* Handles                                                             */
/* ------------------------------------------------------------------ */

static int make_handle(int task, int slot, unsigned gen) {
    unsigned long h = ((unsigned long)gen << 6)
                    | ((unsigned long)task << 3)
                    | (unsigned long)slot;
    return (int)h;
}

/*
 * Resolve a handle in `task`'s table. Returns the slot on success, NULL if the
 * handle is not usable by this task (bad handle / revoked / invalidated).
 */
static cap_slot_t *lookup(int task, int handle) {
    unsigned h, gen;
    int slot, htask;
    cap_slot_t *c;
    blob_slot_t *b;

    if (task < 0 || task >= CAP_MAX_TASKS) return NULL;
    if (!task_alive[task]) return NULL;
    if (handle < 0) return NULL;

    h    = (unsigned)handle;
    slot = (int)(h & 7u);
    htask = (int)((h >> 3) & 7u);
    gen  = h >> 6;

    if (slot >= CAP_MAX_CAPS) return NULL;
    if (htask != task) return NULL;   /* handle was issued to another task */

    c = &caps[task][slot];
    if (!c->alive) return NULL;
    if (c->gen != gen) return NULL;

    /* The designated blob must still be the very same live blob. */
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS) return NULL;
    b = &blobs[c->blob];
    if (!b->alive || b->gen != c->blob_gen) return NULL;

    return c;
}

static int slot_index_of(int task, const cap_slot_t *c) {
    return (int)(c - &caps[task][0]);
}

static void drop_slot(cap_slot_t *c) {
    c->alive       = 0;
    c->gen         = fresh_gen();
    c->rights      = 0;
    c->blob        = -1;
    c->blob_gen    = 0;
    c->parent_task = -1;
    c->parent_slot = -1;
    c->parent_gen  = 0;
}

static int free_slot_in(int task) {
    int s;
    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!caps[task][s].alive) return s;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

int cap_init(void) {
    int t, s, i;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        task_alive[t] = 0;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            drop_slot(&caps[t][s]);
        }
    }
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        blobs[i].alive = 0;
        blobs[i].gen   = fresh_gen();
        blobs[i].owner = -1;
        blobs[i].size  = 0;
        memset(blobs[i].data, 0, sizeof blobs[i].data);
    }
    return 0;
}

int cap_task_create(void) {
    int t, s;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_alive[t]) {
            task_alive[t] = 1;
            for (s = 0; s < CAP_MAX_CAPS; s++) drop_slot(&caps[t][s]);
            return t;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* Blobs                                                               */
/* ------------------------------------------------------------------ */

int cap_blob_create(int task, unsigned long bytes) {
    int           bs, cs;
    blob_slot_t  *b;
    cap_slot_t   *c;
    unsigned      bgen;

    if (task < 0 || task >= CAP_MAX_TASKS) return -1;
    if (!task_alive[task]) return -1;
    if (bytes < 1ul || bytes > (unsigned long)CAP_BLOB_BYTES) return -1;

    /* Reserve both a blob slot and a capability slot before committing. */
    for (bs = 0; bs < CAP_MAX_BLOBS; bs++) {
        if (!blobs[bs].alive) break;
    }
    if (bs == CAP_MAX_BLOBS) return -1;

    cs = free_slot_in(task);
    if (cs < 0) return -1;

    b = &blobs[bs];
    b->alive = 1;
    b->gen   = fresh_gen();
    b->owner = task;
    b->size  = bytes;
    bgen     = b->gen;

    c = &caps[task][cs];
    c->alive       = 1;
    c->gen         = fresh_gen();
    c->blob        = bs;
    c->blob_gen    = bgen;
    c->rights      = CAP_READ | CAP_WRITE | CAP_GRANT;
    c->parent_task = -1;
    c->parent_slot = -1;
    c->parent_gen  = 0u;

    return make_handle(task, cs, c->gen);
}

int cap_blob_destroy(int task, int handle) {
    cap_slot_t  *c;
    blob_slot_t *b;
    int          t, s, bs;
    unsigned     bgen;

    c = lookup(task, handle);
    if (c == NULL) return -CAP_EINVAL;

    bs = c->blob;
    b  = &blobs[bs];
    if (b->owner != task) return -CAP_EPERM;

    /* Invalidate every capability on this blob, in every task. */
    bgen = b->gen;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            cap_slot_t *d = &caps[t][s];
            if (d->alive && d->blob == bs && d->blob_gen == bgen) {
                drop_slot(d);
            }
        }
    }

    b->alive = 0;
    b->gen   = fresh_gen();
    b->owner = -1;
    b->size  = 0;

    return 0;
}

/* ------------------------------------------------------------------ */
/* Queries                                                             */
/* ------------------------------------------------------------------ */

unsigned long cap_blob_size(int task, int handle) {
    cap_slot_t *c = lookup(task, handle);
    if (c == NULL) return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle) {
    cap_slot_t *c = lookup(task, handle);
    if (c == NULL) return -1;
    return c->rights;
}

/* ------------------------------------------------------------------ */
/* Byte access                                                         */
/* ------------------------------------------------------------------ */

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len) {
    cap_slot_t  *c;
    blob_slot_t *b;
    unsigned long size;

    c = lookup(task, handle);
    if (c == NULL) return -CAP_EINVAL;
    if (!(c->rights & CAP_READ)) return -CAP_EPERM;

    b    = &blobs[c->blob];
    size = b->size;

    if (off > size) return -CAP_EFAULT;
    if (len == 0ul) return 0;                 /* no access to dst at all */
    if (len > size - off) return -CAP_EFAULT; /* covers off + len overflow */
    if (dst == NULL) return -CAP_EFAULT;

    memcpy(dst, b->data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len) {
    cap_slot_t  *c;
    blob_slot_t *b;
    unsigned long size;

    c = lookup(task, handle);
    if (c == NULL) return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE)) return -CAP_EPERM;

    b    = &blobs[c->blob];
    size = b->size;

    if (off > size) return -CAP_EFAULT;
    if (len == 0ul) return 0;                 /* no access to src at all */
    if (len > size - off) return -CAP_EFAULT;
    if (src == NULL) return -CAP_EFAULT;

    memcpy(b->data + off, src, (size_t)len);
    return (long)len;
}

/* ------------------------------------------------------------------ */
/* Derivation and revocation                                           */
/* ------------------------------------------------------------------ */

int cap_grant(int task, int handle, int to_task, int rights) {
    cap_slot_t *c;
    cap_slot_t *n;
    int         pslot, nslot;

    c = lookup(task, handle);
    if (c == NULL) return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS) return -CAP_EINVAL;
    if (!task_alive[to_task]) return -CAP_EINVAL;

    /* The requested rights must be a well-formed, non-empty mask. */
    if (rights == 0) return -CAP_EINVAL;
    if ((rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0) return -CAP_EINVAL;

    /* Only a capability that itself holds CAP_GRANT may derive from itself. */
    if (!(c->rights & CAP_GRANT)) return -CAP_EPERM;

    /* ... and it may never confer more than it holds. */
    if ((rights & ~c->rights) != 0) return -CAP_EINVAL;

    nslot = free_slot_in(to_task);
    if (nslot < 0) return -CAP_ENOSPC;

    pslot = slot_index_of(task, c);

    n = &caps[to_task][nslot];
    n->alive       = 1;
    n->gen         = fresh_gen();
    n->blob        = c->blob;
    n->blob_gen    = c->blob_gen;
    n->rights      = rights;
    n->parent_task = task;
    n->parent_slot = pslot;
    n->parent_gen  = c->gen;

    return make_handle(to_task, nslot, n->gen);
}

int cap_revoke(int task, int handle) {
    struct mark { int task; int slot; unsigned gen; };
    struct mark wl[CAP_MAX_TASKS * CAP_MAX_CAPS + 1];
    cap_slot_t *c;
    int n, i, t, s, idx;

    c = lookup(task, handle);
    if (c == NULL) return -CAP_EINVAL;

    idx = slot_index_of(task, c);

    /* Breadth-first cascade; the given capability itself survives. */
    n = 0;
    wl[n].task = task;
    wl[n].slot = idx;
    wl[n].gen  = c->gen;
    n++;

    for (i = 0; i < n; i++) {
        for (t = 0; t < CAP_MAX_TASKS; t++) {
            for (s = 0; s < CAP_MAX_CAPS; s++) {
                cap_slot_t *d = &caps[t][s];
                if (!d->alive) continue;
                if (d->parent_task != wl[i].task) continue;
                if (d->parent_slot != wl[i].slot) continue;
                if (d->parent_gen  != wl[i].gen)  continue;

                /* d is a derived capability: kill it, then kill its own
                 * descendants in turn. */
                if (n < (int)(sizeof wl / sizeof wl[0])) {
                    wl[n].task = t;
                    wl[n].slot = s;
                    wl[n].gen  = d->gen;
                    n++;
                }
                drop_slot(d);
            }
        }
    }

    return 0;
}
