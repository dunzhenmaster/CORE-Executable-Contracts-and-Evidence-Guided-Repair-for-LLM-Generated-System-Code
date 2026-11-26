#include "capability.h"

#include <string.h>

/*
 * Capability-based object manager.
 *
 * All state lives in fixed-size static tables: no allocator, no threads.
 *
 * Handles are opaque, task-local tokens. A handle encodes the capability
 * slot and a globally unique generation stamp: (generation << SLOT_BITS) | slot.
 * A global generation counter makes every issued handle unique, so a handle
 * can never be valid for any task other than the one it was issued to, and
 * once a slot is reused an old handle fails validation forever.
 */

#define SLOT_BITS 3u                       /* CAP_MAX_CAPS == 8 */
#define SLOT_MASK ((1u << SLOT_BITS) - 1u)
#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

struct blob {
    int used;
    int owner;                            /* owning task id */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

struct cap {
    int used;                             /* slot occupied */
    int alive;                            /* not revoked / not invalidated */
    int gen;                              /* global generation stamped at issue */
    int blob;                             /* blob table index */
    int rights;                           /* rights bitmask */
    int parent_task;                      /* derivation parent, -1 for creator caps */
    int parent_slot;
    int parent_gen;
};

struct task {
    int used;
    struct cap caps[CAP_MAX_CAPS];
};

static struct task g_tasks[CAP_MAX_TASKS];
static struct blob g_blobs[CAP_MAX_BLOBS];
static int g_gen;                         /* global handle generation counter */

static int task_alive(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_tasks[task].used;
}

static int make_handle(int slot, int gen)
{
    return (int)(((unsigned)gen << SLOT_BITS) | (unsigned)slot);
}

/* Resolve an opaque, task-local handle. NULL means bad handle (-CAP_EINVAL). */
static struct cap *resolve_cap(int task, int handle)
{
    if (!task_alive(task) || handle < 0)
        return NULL;
    unsigned slot = (unsigned)handle & SLOT_MASK;
    unsigned gen = (unsigned)handle >> SLOT_BITS;
    if (gen == 0u || slot >= CAP_MAX_CAPS)
        return NULL;
    struct cap *c = &g_tasks[task].caps[slot];
    if (!c->used || !c->alive || c->gen != (int)gen)
        return NULL;
    return c;
}

static int alloc_cap_slot(int task)
{
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!g_tasks[task].caps[i].used)
            return i;
    }
    return -1;
}

static int alloc_blob_slot(void)
{
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!g_blobs[i].used)
            return i;
    }
    return -1;
}

/* True if cap `c` is a (transitive) descendant of the cap identified by
 * (ptask, pslot, pgen). The target itself is never its own descendant. */
static int is_descendant_of(const struct cap *c, int ptask, int pslot, int pgen)
{
    int t = c->parent_task;
    int s = c->parent_slot;
    int g = c->parent_gen;

    while (t >= 0) {
        if (t == ptask && s == pslot && g == pgen)
            return 1;
        const struct cap *p = &g_tasks[t].caps[s];
        if (!p->used || p->gen != g)
            return 0;                     /* dangling link: chain ends here */
        t = p->parent_task;
        s = p->parent_slot;
        g = p->parent_gen;
    }
    return 0;
}

int cap_init(void)
{
    memset(g_tasks, 0, sizeof g_tasks);
    memset(g_blobs, 0, sizeof g_blobs);
    g_gen = 0;
    return 0;
}

int cap_task_create(void)
{
    for (int i = 0; i < CAP_MAX_TASKS; i++) {
        if (!g_tasks[i].used) {
            g_tasks[i].used = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (!task_alive(task))
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    int bi = alloc_blob_slot();
    if (bi < 0)
        return -1;
    int si = alloc_cap_slot(task);
    if (si < 0)
        return -1;                        /* no partial state: nothing touched yet */

    struct blob *b = &g_blobs[bi];
    b->used = 1;
    b->owner = task;
    b->size = bytes;
    memset(b->data, 0, sizeof b->data);   /* initial content is unspecified */

    struct cap *c = &g_tasks[task].caps[si];
    c->used = 1;
    c->alive = 1;
    c->gen = ++g_gen;
    c->blob = bi;
    c->rights = ALL_RIGHTS;
    c->parent_task = -1;
    c->parent_slot = -1;
    c->parent_gen = 0;

    return make_handle(si, c->gen);
}

int cap_blob_destroy(int task, int handle)
{
    struct cap *c = resolve_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;

    int bi = c->blob;
    if (g_blobs[bi].owner != task)
        return -CAP_EPERM;                /* only the owning task may destroy */

    /* Invalidate every capability on this blob in every task; freeing the
     * slots is safe because no surviving cap can derive from a dead one. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap *p = &g_tasks[t].caps[s];
            if (p->used && p->alive && p->blob == bi)
                memset(p, 0, sizeof *p);
        }
    }
    memset(&g_blobs[bi], 0, sizeof g_blobs[bi]);
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct cap *c = resolve_cap(task, handle);
    if (!c)
        return (unsigned long)-1;
    return g_blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    struct cap *c = resolve_cap(task, handle);
    if (!c)
        return -1;
    return c->rights;
}

static long transfer(int task, int handle, unsigned long off,
                     void *buf, unsigned long len, int is_write)
{
    struct cap *c = resolve_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;

    int need = is_write ? CAP_WRITE : CAP_READ;
    if (!(c->rights & need))
        return -CAP_EPERM;

    unsigned long size = g_blobs[c->blob].size;
    /* Range check precedes the zero-length short circuit: off > size faults
     * even when len == 0. size - off cannot underflow after the first test. */
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;                         /* no-op: pointer is not examined */
    if (buf == NULL)
        return -CAP_EFAULT;

    unsigned char *data = g_blobs[c->blob].data;
    if (is_write)
        memcpy(data + off, buf, len);
    else
        memcpy(buf, data + off, len);
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    return transfer(task, handle, off, dst, len, 0);
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    return transfer(task, handle, off, (void *)src, len, 1);
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct cap *c = resolve_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (!task_alive(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~ALL_RIGHTS) != 0)
        return -CAP_EINVAL;               /* empty or undefined bits: bad argument */
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;                /* caller cannot grant at all */
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;                /* cannot confer rights not held */

    int si = alloc_cap_slot(to_task);
    if (si < 0)
        return -CAP_ENOSPC;               /* no partial state */

    int caller_slot = (int)(c - g_tasks[task].caps);
    struct cap *n = &g_tasks[to_task].caps[si];
    n->used = 1;
    n->alive = 1;
    n->gen = ++g_gen;
    n->blob = c->blob;
    n->rights = rights;
    n->parent_task = task;
    n->parent_slot = caller_slot;
    n->parent_gen = c->gen;

    return make_handle(si, n->gen);
}

int cap_revoke(int task, int handle)
{
    struct cap *c = resolve_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;

    int target_slot = (int)(c - g_tasks[task].caps);
    int target_gen = c->gen;

    /* Pass 1: identify every transitive descendant while all links are
     * intact (wiping a parent mid-scan would orphan the chain walk). */
    struct { int t; int s; } victims[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int nvictims = 0;

    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap *p = &g_tasks[t].caps[s];
            if (p->used && p->alive &&
                is_descendant_of(p, task, target_slot, target_gen)) {
                victims[nvictims].t = t;
                victims[nvictims].s = s;
                nvictims++;
            }
        }
    }

    /* Pass 2: invalidate. The called capability itself is never listed. */
    for (int i = 0; i < nvictims; i++)
        memset(&g_tasks[victims[i].t].caps[victims[i].s], 0,
               sizeof(struct cap));

    return 0;
}
