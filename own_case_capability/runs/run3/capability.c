/*
 * capability.c -- a small capability-based object manager (microkernel style).
 *
 * Everything lives in fixed static tables: no allocator, no threads, no
 * signals, no filesystem.
 *
 * Handles are opaque tokens, not indices.  A handle packs the task that owns
 * the capability slot, the slot index and a per-slot generation:
 *
 *     handle = (task << 16) | (slot << 8) | generation
 *
 * Because the owning task is part of the token, a handle lifted out of one
 * task's table and presented with another task id decodes to a mismatch and is
 * a bad handle (-CAP_EINVAL).  Because the generation is part of the token, the
 * value of a handle whose slot is later reused -- or whose blob is later
 * invalidated -- never matches a live entry again, so stale handles stay
 * unusable forever.
 */

#include "capability.h"

#include <string.h>

/* ------------------------------------------------------------------ packs */

#define H_TASK_SHIFT 16
#define H_SLOT_SHIFT  8
#define H_TASK_MASK  0x3Fu
#define H_SLOT_MASK  0xFFu
#define H_GEN_MASK   0xFFu

#define CAP_ANYRIGHT (CAP_READ | CAP_WRITE | CAP_GRANT)

/* ------------------------------------------------------------ blob table */

typedef struct {
    unsigned char used;  /* slot holds a live blob */
    unsigned char owner; /* task that created the blob */
    unsigned int  gen;   /* bumped on every (re)use and on destroy */
    unsigned long size;  /* 1 .. CAP_BLOB_BYTES */
    unsigned char data[CAP_BLOB_BYTES];
} blob_t;

/* -------------------------------------------------- capability slot table */

typedef struct {
    unsigned char used;  /* slot holds a capability (live or dead) */
    unsigned char dead;  /* revoked / invalidated: slot reusable, handle not */
    unsigned char gen;   /* bumped whenever the slot is (re)used */
    unsigned char blob;  /* blob index this capability points at */
    unsigned int  blob_gen; /* generation of that blob when installed */
    int           rights;
    unsigned char has_parent; /* link back to the capability we derive from */
    unsigned char par_task;
    unsigned char par_slot;
    unsigned char par_gen;
} cap_t;

static blob_t        g_blobs[CAP_MAX_BLOBS];
static cap_t         g_caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static unsigned char g_task_used[CAP_MAX_TASKS];

/* ------------------------------------------------------------- utilities */

static unsigned char bump_cap_gen(unsigned char g)
{
    g = (unsigned char)(g + 1);
    if (g == 0) g = 1;
    return g;
}

static unsigned int bump_blob_gen(unsigned int g)
{
    g = g + 1;
    if (g == 0) g = 1;
    return g;
}

static int handle_of(int task, int slot, unsigned int gen)
{
    return (int)(((unsigned)task << H_TASK_SHIFT) |
                 ((unsigned)slot << H_SLOT_SHIFT) |
                 ((unsigned)gen & H_GEN_MASK));
}

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_task_used[task];
}

/*
 * Resolve a handle against a task.  Returns the slot index on success, or -1 if
 * the handle is not a live capability of exactly this task (bad handle).
 */
static int resolve(int task, int handle)
{
    int htask, hslot, hgen;
    cap_t *c;
    const blob_t *b;

    if (!task_valid(task)) return -1;
    if (handle < 0) return -1;

    htask = (int)(((unsigned)handle >> H_TASK_SHIFT) & H_TASK_MASK);
    hslot = (int)(((unsigned)handle >> H_SLOT_SHIFT) & H_SLOT_MASK);
    hgen  = (int)((unsigned)handle & H_GEN_MASK);

    if (htask != task) return -1;             /* a handle belongs to its task */
    if (hslot >= CAP_MAX_CAPS) return -1;

    c = &g_caps[task][hslot];
    if (!c->used || c->dead) return -1;
    if ((int)c->gen != hgen) return -1;

    if (c->blob >= CAP_MAX_BLOBS) return -1;
    b = &g_blobs[c->blob];
    if (!b->used) return -1;
    if (b->gen != c->blob_gen) return -1;

    return hslot;
}

/* Is the capability this slot derives from gone? */
static int parent_gone(const cap_t *c)
{
    const cap_t *p;

    if (!c->has_parent) return 0;
    p = &g_caps[c->par_task][c->par_slot];
    if (!p->used || p->dead) return 1;
    if ((unsigned char)p->gen != c->par_gen) return 1;
    return 0;
}

/*
 * Death falls down the derivation tree: a capability dies once the capability
 * it was derived from is gone.  Iterate to a fixpoint (the tables are tiny).
 */
static void settle_deaths(void)
{
    int changed = 1;

    while (changed) {
        int t, s;
        changed = 0;
        for (t = 0; t < CAP_MAX_TASKS; t++) {
            for (s = 0; s < CAP_MAX_CAPS; s++) {
                cap_t *c = &g_caps[t][s];
                if (!c->used || c->dead) continue;
                if (parent_gone(c)) {
                    c->dead = 1;
                    changed = 1;
                }
            }
        }
    }
}

static int find_free_slot(int task)
{
    int s;
    for (s = 0; s < CAP_MAX_CAPS; s++) {
        cap_t *c = &g_caps[task][s];
        if (!c->used || c->dead) return s;
    }
    return -1;
}

static void install_cap(int task, int slot, int blob, unsigned int blob_gen,
                        int rights, int has_parent, int par_task, int par_slot,
                        unsigned char par_gen)
{
    cap_t *c = &g_caps[task][slot];

    c->gen = bump_cap_gen(c->gen);
    c->used = 1;
    c->dead = 0;
    c->blob = (unsigned char)blob;
    c->blob_gen = blob_gen;
    c->rights = rights;
    c->has_parent = (unsigned char)(has_parent ? 1 : 0);
    c->par_task = (unsigned char)par_task;
    c->par_slot = (unsigned char)par_slot;
    c->par_gen = par_gen;
}

/* ------------------------------------------------------------------- API */

int cap_init(void)
{
    int t, s, b;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        g_task_used[t] = 0;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            cap_t *c = &g_caps[t][s];
            c->used = 0;
            c->dead = 0;
            c->gen = 0;
            c->blob = 0;
            c->blob_gen = 0;
            c->rights = 0;
            c->has_parent = 0;
            c->par_task = 0;
            c->par_slot = 0;
            c->par_gen = 0;
        }
    }
    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        blob_t *bl = &g_blobs[b];
        bl->used = 0;
        bl->owner = 0;
        bl->gen = 0;
        bl->size = 0;
        memset(bl->data, 0, sizeof bl->data);
    }
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_task_used[t]) {
            int s;
            g_task_used[t] = 1;
            for (s = 0; s < CAP_MAX_CAPS; s++) {
                g_caps[t][s].used = 0;
                g_caps[t][s].dead = 0;
            }
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int slot, b;
    blob_t *bl;

    if (!task_valid(task)) return -1;
    if (bytes < 1 || bytes > (unsigned long)CAP_BLOB_BYTES) return -1;

    slot = find_free_slot(task);
    if (slot < 0) return -1; /* no free capability slot */

    for (b = 0; b < CAP_MAX_BLOBS; b++)
        if (!g_blobs[b].used) break;
    if (b == CAP_MAX_BLOBS) return -1; /* no free blob slot */

    bl = &g_blobs[b];
    bl->gen = bump_blob_gen(bl->gen);
    bl->used = 1;
    bl->owner = (unsigned char)task;
    bl->size = bytes;

    /* The creator's capability carries every right and derives from nothing. */
    install_cap(task, slot, b, bl->gen, CAP_ANYRIGHT, 0, 0, 0, 0);
    return handle_of(task, slot, g_caps[task][slot].gen);
}

int cap_blob_destroy(int task, int handle)
{
    int slot, t, s;
    cap_t *c;
    blob_t *bl;

    slot = resolve(task, handle);
    if (slot < 0) return -CAP_EINVAL;

    c = &g_caps[task][slot];
    bl = &g_blobs[c->blob];

    if ((int)bl->owner != task) return -CAP_EPERM; /* only the owner destroys */

    /* Invalidate every capability on this blob, in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            cap_t *o = &g_caps[t][s];
            if (!o->used || o->dead) continue;
            if ((int)o->blob == (int)c->blob && o->blob_gen == bl->gen)
                o->dead = 1;
        }
    }

    /* Free the blob slot; its generation retires the stale references. */
    bl->used = 0;
    bl->owner = 0;
    bl->size = 0;
    bl->gen = bump_blob_gen(bl->gen);
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int slot = resolve(task, handle);

    if (slot < 0) return (unsigned long)-1;
    return g_blobs[g_caps[task][slot].blob].size;
}

int cap_rights(int task, int handle)
{
    int slot = resolve(task, handle);

    if (slot < 0) return -1;
    return g_caps[task][slot].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int slot = resolve(task, handle);
    const cap_t *c;
    const blob_t *bl;

    if (slot < 0) return -CAP_EINVAL;

    c = &g_caps[task][slot];
    if (!(c->rights & CAP_READ)) return -CAP_EPERM;

    bl = &g_blobs[c->blob];
    if (off > bl->size) return -CAP_EFAULT;
    if (len > bl->size - off) return -CAP_EFAULT;
    if (len == 0) return 0; /* transfers nothing, pointer not examined */
    if (dst == NULL) return -CAP_EFAULT;

    memcpy(dst, bl->data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    int slot = resolve(task, handle);
    const cap_t *c;
    blob_t *bl;

    if (slot < 0) return -CAP_EINVAL;

    c = &g_caps[task][slot];
    if (!(c->rights & CAP_WRITE)) return -CAP_EPERM;

    bl = &g_blobs[c->blob];
    if (off > bl->size) return -CAP_EFAULT;
    if (len > bl->size - off) return -CAP_EFAULT;
    if (len == 0) return 0; /* transfers nothing, pointer not examined */
    if (src == NULL) return -CAP_EFAULT;

    memcpy(bl->data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int slot, free_slot;
    cap_t *c;
    unsigned int blob_gen;

    /* A request that is empty or names undefined bits is a bad argument. */
    if (rights == 0 || (rights & ~CAP_ANYRIGHT) != 0) return -CAP_EINVAL;
    if (!task_valid(to_task)) return -CAP_EINVAL;

    slot = resolve(task, handle);
    if (slot < 0) return -CAP_EINVAL;

    c = &g_caps[task][slot];

    /* Missing CAP_GRANT and an over-broad request are refusals of authority. */
    if (!(c->rights & CAP_GRANT)) return -CAP_EPERM;
    if ((rights & ~c->rights) != 0) return -CAP_EPERM;

    free_slot = find_free_slot(to_task);
    if (free_slot < 0) return -CAP_ENOSPC;

    blob_gen = c->blob_gen;
    install_cap(to_task, free_slot, c->blob, blob_gen, rights,
                1, task, slot, c->gen);
    return handle_of(to_task, free_slot, g_caps[to_task][free_slot].gen);
}

int cap_revoke(int task, int handle)
{
    int slot = resolve(task, handle);

    if (slot < 0) return -CAP_EINVAL;

    /*
     * Revocation kills everything derived from the capability -- directly or
     * transitively, in every task -- while the capability itself survives.
     * Marking the victim dead for one settling pass and then restoring it makes
     * the derivation rule do all the work: its children (and theirs) die, and
     * nothing is ever revived.
     */
    g_caps[task][slot].dead = 1;
    settle_deaths();
    g_caps[task][slot].dead = 0;
    return 0;
}
