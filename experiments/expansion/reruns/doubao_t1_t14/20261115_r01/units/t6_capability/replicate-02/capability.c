#include "capability.h"

#include <string.h>

/*
 * Fixed-table capability manager. No dynamic allocation, threads, signals or
 * I/O: all state lives in the two static tables below.
 *
 * Handle encoding (handles are opaque tokens, never raw indices):
 *
 *   bits 0..2  : capability slot within the task's table (0..CAP_MAX_CAPS-1)
 *   bits 3..5  : task id the handle belongs to
 *   bits 6..   : per-slot generation, bumped every time the slot is (re)used
 *
 * Binding the task id into the handle makes a handle issued to one task a bad
 * handle for every other task. Bumping the slot generation when a capability is
 * invalidated (revocation, blob destruction) keeps old handle values unusable
 * even after the slot is handed out again. Blob slots carry their own
 * generation so capabilities outliving a destroyed blob fail once the blob
 * slot is reused.
 */

#define HANDLE_SLOT_BITS  3
#define HANDLE_TASK_SHIFT HANDLE_SLOT_BITS
#define HANDLE_GEN_SHIFT  6
#define HANDLE_SLOT_MASK  ((1u << HANDLE_SLOT_BITS) - 1u)
#define HANDLE_TASK_MASK  ((1u << HANDLE_SLOT_BITS) - 1u)

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

#define NO_PARENT (-1)

typedef struct {
    int           used;
    int           alive;
    int           owner;                 /* owning task id */
    unsigned long size;                  /* usable bytes */
    unsigned      gen;                   /* bumped on create / destroy */
    unsigned char data[CAP_BLOB_BYTES];
} blob_t;

typedef struct {
    int      used;                       /* slot occupied */
    int      blob;                       /* index into blobs[] */
    int      rights;                     /* CAP_* bitmask */
    unsigned blob_gen;                   /* blob generation at install time */
    unsigned slot_gen;                   /* generation encoded in the handle */
    int      parent_task;                /* derivation parent, or NO_PARENT */
    int      parent_slot;
    unsigned parent_gen;                 /* parent's slot_gen at derivation */
} cap_t;

typedef struct {
    int   used;
    cap_t caps[CAP_MAX_CAPS];
} task_t;

static task_t tasks[CAP_MAX_TASKS];
static blob_t blobs[CAP_MAX_BLOBS];

static int make_handle(int task, int slot, unsigned gen)
{
    return (int)(((gen << HANDLE_GEN_SHIFT) & ~0u) |
                 ((unsigned)task << HANDLE_TASK_SHIFT) |
                 (unsigned)slot);
}

/* Resolve (task, handle) to its capability and blob. Returns the slot, or -1
 * for any kind of bad/invalid handle. */
static int cap_lookup(int task, int handle, cap_t **cap_out, blob_t **blob_out)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return -1;
    if (handle < 0)
        return -1;

    int      slot  = handle & (int)HANDLE_SLOT_MASK;
    int      htask = (handle >> HANDLE_TASK_SHIFT) & (int)HANDLE_TASK_MASK;
    unsigned gen   = (unsigned)handle >> HANDLE_GEN_SHIFT;

    if (htask != task || slot >= CAP_MAX_CAPS)
        return -1;

    cap_t *c = &tasks[task].caps[slot];
    if (!c->used || c->slot_gen != gen)
        return -1;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS)
        return -1;

    blob_t *b = &blobs[c->blob];
    if (!b->used || !b->alive || b->gen != c->blob_gen)
        return -1;

    *cap_out  = c;
    *blob_out = b;
    return slot;
}

/* Allocate a capability slot in task's table. Bumps the slot generation so any
 * handle previously issued for this slot is dead. */
static int alloc_cap_slot(int task)
{
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        cap_t *c = &tasks[task].caps[s];
        if (!c->used) {
            memset(c, 0, sizeof(*c));
            c->used     = 1;
            c->blob     = -1;
            c->slot_gen++;
            return s;
        }
    }
    return -1;
}

static void free_cap_slot(int task, int slot)
{
    cap_t *c = &tasks[task].caps[slot];
    memset(c, 0, sizeof(*c));
    /* Generation keeps advancing: the freed handle value can never resolve
     * again, even when the slot is reused later. */
    c->slot_gen++;
}

int cap_init(void)
{
    memset(tasks, 0, sizeof(tasks));
    memset(blobs, 0, sizeof(blobs));
    return 0;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used) {
            memset(&tasks[t], 0, sizeof(tasks[t]));
            tasks[t].used = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    int bi = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].used) {
            bi = i;
            break;
        }
    }
    if (bi < 0)
        return -1;

    /* Reserve the capability slot before committing the blob so a full cap
     * table cannot strand an allocated blob slot. */
    int cs = alloc_cap_slot(task);
    if (cs < 0)
        return -1;

    blob_t *b = &blobs[bi];
    memset(b, 0, sizeof(*b));
    b->used  = 1;
    b->alive = 1;
    b->owner = task;
    b->size  = bytes;
    b->gen++;                       /* first (and each reused) incarnation */

    cap_t *c = &tasks[task].caps[cs];
    c->blob        = bi;
    c->rights      = ALL_RIGHTS;
    c->blob_gen    = b->gen;
    c->parent_task = NO_PARENT;
    c->parent_slot = NO_PARENT;
    c->parent_gen  = 0;

    return make_handle(task, cs, c->slot_gen);
}

int cap_blob_destroy(int task, int handle)
{
    cap_t  *c;
    blob_t *b;
    if (cap_lookup(task, handle, &c, &b) < 0)
        return -CAP_EINVAL;
    if (b->owner != task)
        return -CAP_EPERM;

    int bi = c->blob;

    /* Invalidate every capability on this blob in every task. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            cap_t *x = &tasks[t].caps[s];
            if (x->used && x->blob == bi && x->blob_gen == b->gen)
                free_cap_slot(t, s);
        }
    }

    blobs[bi].used  = 0;
    blobs[bi].alive = 0;
    blobs[bi].gen++;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_t  *c;
    blob_t *b;
    if (cap_lookup(task, handle, &c, &b) < 0)
        return (unsigned long)-1;
    return b->size;
}

int cap_rights(int task, int handle)
{
    cap_t  *c;
    blob_t *b;
    if (cap_lookup(task, handle, &c, &b) < 0)
        return -1;
    return c->rights;
}

static long range_check(const blob_t *b, unsigned long off, unsigned long len)
{
    /* Usable range is [0, size); off <= size is required even for len == 0. */
    if (off > b->size)
        return -CAP_EFAULT;
    if (len > b->size - off)       /* equivalent to off + len > size, no overflow */
        return -CAP_EFAULT;
    return 0;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    cap_t  *c;
    blob_t *b;
    if (cap_lookup(task, handle, &c, &b) < 0)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    if (range_check(b, off, len) < 0)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;                  /* pointer is not examined */
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    cap_t  *c;
    blob_t *b;
    if (cap_lookup(task, handle, &c, &b) < 0)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    if (range_check(b, off, len) < 0)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;                  /* pointer is not examined */
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(b->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_t  *caller;
    blob_t *b;
    if (cap_lookup(task, handle, &caller, &b) < 0)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !tasks[to_task].used)
        return -CAP_EINVAL;

    /* Empty requests and undefined bits are bad arguments. */
    if (rights == 0 || (rights & ~ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    /* Refusals of authority: grant right missing, or asking for more than
     * the caller holds. */
    if (!(caller->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~caller->rights) != 0)
        return -CAP_EPERM;

    int cs = alloc_cap_slot(to_task);
    if (cs < 0)
        return -CAP_ENOSPC;

    cap_t *nc = &tasks[to_task].caps[cs];
    nc->blob        = caller->blob;
    nc->rights      = rights;
    nc->blob_gen    = b->gen;
    nc->parent_task = task;
    nc->parent_slot = handle & (int)HANDLE_SLOT_MASK;
    nc->parent_gen  = caller->slot_gen;

    return make_handle(to_task, cs, nc->slot_gen);
}

int cap_revoke(int task, int handle)
{
    cap_t  *root;
    blob_t *b;
    if (cap_lookup(task, handle, &root, &b) < 0)
        return -CAP_EINVAL;

    int root_slot = handle & (int)HANDLE_SLOT_MASK;
    unsigned root_gen = root->slot_gen;

    /* Pass 1: mark every capability transitively derived from the root. The
     * root itself is never marked, so it survives. Nothing is freed during
     * this pass, so parent generation tags stay valid while we walk. */
    int mark[CAP_MAX_TASKS][CAP_MAX_CAPS];
    memset(mark, 0, sizeof(mark));

    struct { int t; int s; } work[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int wn = 0;

    /* Seed with direct children of the root. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            cap_t *x = &tasks[t].caps[s];
            if (x->used &&
                x->parent_task == task &&
                x->parent_slot == root_slot &&
                x->parent_gen  == root_gen) {
                mark[t][s] = 1;
                work[wn].t = t;
                work[wn].s = s;
                wn++;
            }
        }
    }

    /* BFS: enqueue children of every marked capability. */
    for (int wi = 0; wi < wn; wi++) {
        int   pt = work[wi].t;
        int   ps = work[wi].s;
        unsigned pg = tasks[pt].caps[ps].slot_gen;

        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            if (!tasks[t].used)
                continue;
            for (int s = 0; s < CAP_MAX_CAPS; s++) {
                cap_t *x = &tasks[t].caps[s];
                if (x->used && !mark[t][s] &&
                    x->parent_task == pt &&
                    x->parent_slot == ps &&
                    x->parent_gen  == pg) {
                    mark[t][s] = 1;
                    work[wn].t = t;
                    work[wn].s = s;
                    wn++;
                }
            }
        }
    }

    /* Pass 2: free everything marked. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            if (mark[t][s])
                free_cap_slot(t, s);
        }
    }

    return 0;
}
