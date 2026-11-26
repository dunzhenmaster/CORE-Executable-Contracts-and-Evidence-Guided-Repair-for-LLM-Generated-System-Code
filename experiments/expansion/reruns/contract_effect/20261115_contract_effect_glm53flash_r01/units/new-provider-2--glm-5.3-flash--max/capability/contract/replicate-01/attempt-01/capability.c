#include <string.h>

#include "capability.h"

/*
 * Capability-based object manager.
 *
 * Model (contract.md is the authority):
 *  - tasks are principals, blobs are byte buffers owned by their creator,
 *  - a capability is a slot in exactly one task's capability table,
 *  - handles are opaque tokens: (generation << 8) | slot. A handle only
 *    matches the task/slot/generation it was minted for, so a value passed
 *    with the wrong task id, a revoked slot, or a reused slot is simply a
 *    bad handle (-CAP_EINVAL). A monotonic generation counter makes every
 *    invalidation permanent even when blob or capability slots are reused.
 *
 * No allocator, no threads, no signals: all state lives in the fixed
 * tables below.
 */

#define CAP_GEN_BITS   23
#define CAP_GEN_MASK   ((1u << CAP_GEN_BITS) - 1u)
#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

struct cap_slot {
    int in_use;
    int blob_idx;            /* which blob table entry this designates */
    unsigned blob_gen;       /* generation of that blob entry */
    unsigned gen;            /* generation stamped into handles */
    int rights;
    int ptask;               /* parent capability (derivation origin) */
    int pslot;
    unsigned pgen;           /* parent's generation at grant time */
    int dying;               /* scratch flag used by cap_revoke */
};

struct blob_slot {
    int in_use;
    int owner;               /* task id of the creating task */
    unsigned long size;
    unsigned gen;
    unsigned char data[CAP_BLOB_BYTES];
};

struct task_slot {
    int in_use;
};

static struct task_slot tasks[CAP_MAX_TASKS];
static struct blob_slot blobs[CAP_MAX_BLOBS];
static struct cap_slot caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static unsigned long gen_counter;

static unsigned gen_take(void)
{
    gen_counter++;
    return (unsigned)(gen_counter & CAP_GEN_MASK);
}

static int handle_make(int slot, unsigned gen)
{
    return (int)(((gen & CAP_GEN_MASK) << 8) | (unsigned)slot);
}

static int handle_slot(int handle)
{
    return handle & 0xFF;
}

/* Resolve (task, handle) to a live capability, or NULL if it is a bad
 * handle: wrong task, never issued, revoked, destroyed, or a stale token
 * for a slot that has since been reused. */
static struct cap_slot *lookup(int task, int handle)
{
    int slot;
    struct cap_slot *c;
    struct blob_slot *b;

    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].in_use)
        return NULL;
    if (handle < 0)
        return NULL;
    slot = handle_slot(handle);
    if (slot >= CAP_MAX_CAPS)
        return NULL;
    c = &caps[task][slot];
    if (!c->in_use)
        return NULL;
    if (c->gen != (unsigned)handle >> 8)
        return NULL;
    b = &blobs[c->blob_idx];
    if (!b->in_use || b->gen != c->blob_gen)
        return NULL;
    return c;
}

/* Does the derivation chain that ends at parent (pt,ps,pg) reach target
 * (tt,ts) with generation tg? Generations make stale parent references
 * (a slot cleared and later reused) fail to match. */
static int chain_hits(int pt, int ps, unsigned pg, int tt, int ts, unsigned tg)
{
    int depth;

    for (depth = 0; depth < CAP_MAX_TASKS * CAP_MAX_CAPS + 1; depth++) {
        struct cap_slot *p;

        if (pt < 0)
            return 0;
        if (pt == tt && ps == ts)
            return pg == tg;
        p = &caps[pt][ps];
        if (!p->in_use || p->gen != pg)
            return 0;
        pt = p->ptask;
        ps = p->pslot;
        pg = p->pgen;
    }
    return 0;
}

int cap_init(void)
{
    memset(tasks, 0, sizeof tasks);
    memset(blobs, 0, sizeof blobs);
    memset(caps, 0, sizeof caps);
    gen_counter = 0;
    return 0;
}

int cap_task_create(void)
{
    int i;

    for (i = 0; i < CAP_MAX_TASKS; i++) {
        if (!tasks[i].in_use) {
            tasks[i].in_use = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int bidx = -1, cslot = -1, i;
    struct blob_slot *b;
    struct cap_slot *c;

    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].in_use)
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].in_use) {
            bidx = i;
            break;
        }
    }
    if (bidx < 0)
        return -1;
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (!caps[task][i].in_use) {
            cslot = i;
            break;
        }
    }
    if (cslot < 0)
        return -1; /* nothing partially allocated */

    b = &blobs[bidx];
    b->in_use = 1;
    b->owner = task;
    b->size = bytes;
    b->gen = gen_take();
    memset(b->data, 0, sizeof b->data); /* initial contents unspecified */

    c = &caps[task][cslot];
    memset(c, 0, sizeof *c);
    c->in_use = 1;
    c->blob_idx = bidx;
    c->blob_gen = b->gen;
    c->gen = gen_take();
    c->rights = CAP_ALL_RIGHTS;
    c->ptask = -1;
    return handle_make(cslot, c->gen);
}

int cap_blob_destroy(int task, int handle)
{
    struct cap_slot *c;
    struct blob_slot *b;
    int i, j, idx;

    c = lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;
    idx = c->blob_idx;
    b = &blobs[idx];
    if (b->owner != task)
        return -CAP_EPERM; /* only the owner, rights notwithstanding */

    /* Every capability on this blob, in every task, dies here — including
     * the owner's. Their handle values stay unusable forever. */
    for (i = 0; i < CAP_MAX_TASKS; i++) {
        for (j = 0; j < CAP_MAX_CAPS; j++) {
            struct cap_slot *d = &caps[i][j];

            if (d->in_use && d->blob_idx == idx && d->blob_gen == b->gen)
                memset(d, 0, sizeof *d);
        }
    }
    b->in_use = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct cap_slot *c = lookup(task, handle);

    if (!c)
        return (unsigned long)-1;
    return blobs[c->blob_idx].size;
}

int cap_rights(int task, int handle)
{
    struct cap_slot *c = lookup(task, handle);

    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    struct cap_slot *c;
    struct blob_slot *b;

    c = lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    b = &blobs[c->blob_idx];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT; /* range checked before the zero-length case */
    if (len == 0)
        return 0; /* transfers nothing, pointer not examined */
    if (dst == NULL)
        return -CAP_EFAULT;
    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    struct cap_slot *c;
    struct blob_slot *b;

    c = lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    b = &blobs[c->blob_idx];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT; /* nothing is written on a bad range */
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;
    memcpy(b->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct cap_slot *c, *n;
    int slot = -1, i;

    c = lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !tasks[to_task].in_use)
        return -CAP_EINVAL;
    if (rights == 0 ||
        (rights & ~(int)CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL; /* empty or undefined bits */
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM; /* caller may not grant at all */
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM; /* may not confer rights the caller lacks */
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (!caps[to_task][i].in_use) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -CAP_ENOSPC; /* nothing partially allocated */

    n = &caps[to_task][slot];
    memset(n, 0, sizeof *n);
    n->in_use = 1;
    n->blob_idx = c->blob_idx;
    n->blob_gen = c->blob_gen;
    n->gen = gen_take();
    n->rights = rights;
    n->ptask = task;
    n->pslot = handle_slot(handle);
    n->pgen = c->gen;
    return handle_make(slot, n->gen);
}

int cap_revoke(int task, int handle)
{
    struct cap_slot *t;
    int tt, ts, i, j;
    unsigned tg;

    t = lookup(task, handle);
    if (!t)
        return -CAP_EINVAL;
    tt = task;
    ts = handle_slot(handle);
    tg = t->gen;

    /* Pass 1: mark every live capability derived from the target, directly
     * or transitively, in any task. Chains are walked before anything is
     * cleared so intermediates cannot be lost. */
    for (i = 0; i < CAP_MAX_TASKS; i++) {
        if (!tasks[i].in_use)
            continue;
        for (j = 0; j < CAP_MAX_CAPS; j++) {
            struct cap_slot *c = &caps[i][j];

            if (!c->in_use)
                continue;
            if (i == tt && j == ts)
                continue; /* the revoked capability itself survives */
            if (chain_hits(c->ptask, c->pslot, c->pgen, tt, ts, tg))
                c->dying = 1;
        }
    }

    /* Pass 2: clear the marked slots. Their handle values are dead for
     * good: the generation counter only moves forward. */
    for (i = 0; i < CAP_MAX_TASKS; i++) {
        for (j = 0; j < CAP_MAX_CAPS; j++) {
            if (caps[i][j].dying) {
                memset(&caps[i][j], 0, sizeof caps[i][j]);
            }
        }
    }
    return 0;
}
