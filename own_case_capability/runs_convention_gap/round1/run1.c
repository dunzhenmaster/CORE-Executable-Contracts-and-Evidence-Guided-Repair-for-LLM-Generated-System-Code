/*
 * capability.c -- capability-based object manager.
 *
 * Self-contained: all bookkeeping lives in fixed static tables. No dynamic
 * allocation, no threads, no signals, no file system access.
 *
 * Handle representation
 * ---------------------
 * A handle is local to a task and designates a slot of that task's capability
 * table.  A raw slot index would be ambiguous once the slot is freed and reused,
 * so a handle also carries the generation of the slot it was issued for:
 *
 *     handle = (slot_generation << SLOT_SHIFT) | slot_index
 *
 * Every time a slot is released the generation of that slot is bumped, so any
 * handle issued for the previous occupant of the slot no longer matches and is
 * rejected as a bad handle (-CAP_EINVAL).  This makes invalidation (revocation,
 * blob destroy) permanent even though the slot itself may be handed out again.
 */

#include "capability.h"

#define SLOT_SHIFT 4
#define SLOT_MASK  ((1 << SLOT_SHIFT) - 1)

#define CAP_POOL (CAP_MAX_TASKS * CAP_MAX_CAPS)

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

typedef struct {
    int           in_use;
    int           owner;                 /* task that created it */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} cap_blob_t;

typedef struct {
    int in_use;
    int blob;                            /* blob index this capability names */
    int rights;                          /* rights the capability carries */
    int parent;                          /* id of the capability it was derived from, -1 if root */
    int task;                            /* task whose slot holds this capability */
    int slot;                            /* slot of that task's table */
} cap_rec_t;

typedef struct {
    int           used;
    int           slot[CAP_MAX_CAPS];    /* capability record id, -1 when empty */
    unsigned long gen[CAP_MAX_CAPS];     /* generation of the slot */
} cap_task_t;

static cap_blob_t g_blobs[CAP_MAX_BLOBS];
static cap_rec_t  g_caps[CAP_POOL];
static cap_task_t g_tasks[CAP_MAX_TASKS];

/* ------------------------------------------------------------------ helpers */

static int task_valid(int t)
{
    return t >= 0 && t < CAP_MAX_TASKS && g_tasks[t].used;
}

static int blob_valid(int b)
{
    return b >= 0 && b < CAP_MAX_BLOBS && g_blobs[b].in_use;
}

static int rec_live(int id)
{
    return id >= 0 && id < CAP_POOL && g_caps[id].in_use;
}

static int pool_alloc(void)
{
    int i;
    for (i = 0; i < CAP_POOL; i++)
        if (!g_caps[i].in_use)
            return i;
    return -1;
}

static int slot_alloc(int t)
{
    int i;
    for (i = 0; i < CAP_MAX_CAPS; i++)
        if (g_tasks[t].slot[i] < 0)
            return i;
    return -1;
}

/* Build the handle a slot currently designates. */
static int slot_handle(int t, int slot)
{
    return (int)((g_tasks[t].gen[slot] << SLOT_SHIFT) | (unsigned long)slot);
}

/* Resolve a handle to a capability record id, or -1 if the handle is bad
 * (unknown task, out-of-range slot, empty slot, stale generation). */
static int cap_lookup(int t, int handle)
{
    int slot;
    unsigned long gen;
    int id;

    if (!task_valid(t) || handle < 0)
        return -1;

    slot = handle & SLOT_MASK;
    gen  = (unsigned long)((unsigned int)handle >> SLOT_SHIFT);

    if (slot >= CAP_MAX_CAPS)
        return -1;
    if (g_tasks[t].slot[slot] < 0)
        return -1;
    if (g_tasks[t].gen[slot] != gen)
        return -1;

    id = g_tasks[t].slot[slot];
    if (!rec_live(id))
        return -1;
    return id;
}

/* Drop a capability: free its record and bump the generation of its slot so any
 * handle referencing it becomes permanently unusable. */
static void cap_release(int id)
{
    int t, slot;

    if (!rec_live(id))
        return;

    t    = g_caps[id].task;
    slot = g_caps[id].slot;
    g_caps[id].in_use = 0;
    g_caps[id].parent = -1;

    if (t >= 0 && t < CAP_MAX_TASKS && slot >= 0 && slot < CAP_MAX_CAPS &&
        g_tasks[t].slot[slot] == id) {
        g_tasks[t].slot[slot] = -1;
        g_tasks[t].gen[slot]++;
    }
}

/* Install a fresh capability in task t's table; returns its record id and writes
 * the handle, or -1 when the table is full. */
static int cap_new(int t, int blob, int rights, int parent, int *out_handle)
{
    int id, slot;

    id = pool_alloc();
    if (id < 0)
        return -1;

    slot = slot_alloc(t);
    if (slot < 0) {
        g_caps[id].in_use = 0;
        return -1;
    }

    g_caps[id].in_use = 1;
    g_caps[id].blob   = blob;
    g_caps[id].rights = rights;
    g_caps[id].parent = parent;
    g_caps[id].task   = t;
    g_caps[id].slot   = slot;

    g_tasks[t].slot[slot] = id;

    if (out_handle)
        *out_handle = slot_handle(t, slot);
    return id;
}

/* Revoke the whole derivation subtree rooted at `parent_id`.  When
 * `free_root` is set the root itself is released as well; otherwise it survives
 * and only its descendants are torn down.  Descendants are freed before their
 * parents, and nothing is allocated while walking, so record ids stay valid for
 * the duration of the scan and no freed id can be mistaken for a live one. */
static void revoke_subtree(int parent_id, int free_root)
{
    int i;

    for (i = 0; i < CAP_POOL; i++) {
        if (g_caps[i].in_use && g_caps[i].parent == parent_id)
            revoke_subtree(i, 1);
    }

    if (free_root)
        cap_release(parent_id);
}

/* ------------------------------------------------------------------- public */

int cap_init(void)
{
    int i, j;

    for (i = 0; i < CAP_MAX_TASKS; i++) {
        g_tasks[i].used = 0;
        for (j = 0; j < CAP_MAX_CAPS; j++) {
            g_tasks[i].slot[j] = -1;
            g_tasks[i].gen[j]  = 1;
        }
    }
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        g_blobs[i].in_use = 0;
        g_blobs[i].owner  = -1;
        g_blobs[i].size   = 0;
        for (j = 0; j < CAP_BLOB_BYTES; j++)
            g_blobs[i].data[j] = 0;
    }
    for (i = 0; i < CAP_POOL; i++) {
        g_caps[i].in_use = 0;
        g_caps[i].blob   = -1;
        g_caps[i].rights = 0;
        g_caps[i].parent = -1;
        g_caps[i].task   = -1;
        g_caps[i].slot   = -1;
    }
    return 0;
}

int cap_task_create(void)
{
    int i, j;

    for (i = 0; i < CAP_MAX_TASKS; i++) {
        if (!g_tasks[i].used) {
            g_tasks[i].used = 1;
            for (j = 0; j < CAP_MAX_CAPS; j++) {
                g_tasks[i].slot[j] = -1;
                g_tasks[i].gen[j]  = 1;
            }
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b, id, handle;
    unsigned long k;

    if (!task_valid(task))
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++)
        if (!g_blobs[b].in_use)
            break;
    if (b >= CAP_MAX_BLOBS)
        return -1;

    /* Install the owner's capability first: if the task table is full the blob
     * slot stays free. */
    id = cap_new(task, b, CAP_ALL_RIGHTS, -1, &handle);
    if (id < 0)
        return -1;

    g_blobs[b].in_use = 1;
    g_blobs[b].owner  = task;
    g_blobs[b].size   = bytes;
    for (k = 0; k < bytes; k++)
        g_blobs[b].data[k] = 0;

    return handle;
}

int cap_blob_destroy(int task, int handle)
{
    int id, b, i;

    id = cap_lookup(task, handle);
    if (id < 0)
        return -CAP_EINVAL;

    b = g_caps[id].blob;
    if (!blob_valid(b))
        return -CAP_EINVAL;

    if (g_blobs[b].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability naming this blob, in every task. */
    for (i = 0; i < CAP_POOL; i++)
        if (g_caps[i].in_use && g_caps[i].blob == b)
            cap_release(i);

    g_blobs[b].in_use = 0;
    g_blobs[b].owner  = -1;
    g_blobs[b].size   = 0;

    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int id, b;

    id = cap_lookup(task, handle);
    if (id < 0)
        return (unsigned long)-1;

    b = g_caps[id].blob;
    if (!blob_valid(b))
        return (unsigned long)-1;

    return g_blobs[b].size;
}

int cap_rights(int task, int handle)
{
    int id;

    id = cap_lookup(task, handle);
    if (id < 0)
        return -1;

    return g_caps[id].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    int id, b;
    unsigned long size, i;
    unsigned char *out = (unsigned char *)dst;

    id = cap_lookup(task, handle);
    if (id < 0)
        return -CAP_EINVAL;

    if (!(g_caps[id].rights & CAP_READ))
        return -CAP_EPERM;

    b = g_caps[id].blob;
    if (!blob_valid(b))
        return -CAP_EINVAL;

    if (len == 0)
        return 0;                        /* transfers nothing; pointer not examined */

    if (out == NULL)
        return -CAP_EFAULT;

    size = g_blobs[b].size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;

    for (i = 0; i < len; i++)
        out[i] = g_blobs[b].data[off + i];

    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    int id, b;
    unsigned long size, i;
    const unsigned char *in = (const unsigned char *)src;

    id = cap_lookup(task, handle);
    if (id < 0)
        return -CAP_EINVAL;

    if (!(g_caps[id].rights & CAP_WRITE))
        return -CAP_EPERM;

    b = g_caps[id].blob;
    if (!blob_valid(b))
        return -CAP_EINVAL;

    if (len == 0)
        return 0;

    if (in == NULL)
        return -CAP_EFAULT;

    size = g_blobs[b].size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;

    for (i = 0; i < len; i++)
        g_blobs[b].data[off + i] = in[i];

    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int id, b, held, nh;

    id = cap_lookup(task, handle);
    if (id < 0)
        return -CAP_EINVAL;

    if (!task_valid(to_task))
        return -CAP_EINVAL;

    /* rights must name a non-empty subset of the defined rights */
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;

    held = g_caps[id].rights;
    if (!(held & CAP_GRANT))
        return -CAP_EPERM;

    /* may not confer more than the caller holds */
    if ((rights & ~held) != 0)
        return -CAP_EPERM;

    b = g_caps[id].blob;
    if (!blob_valid(b))
        return -CAP_EINVAL;

    if (cap_new(to_task, b, rights, id, &nh) < 0)
        return -CAP_ENOSPC;

    return nh;
}

int cap_revoke(int task, int handle)
{
    int id;

    id = cap_lookup(task, handle);
    if (id < 0)
        return -CAP_EINVAL;

    /* Tear down every capability derived (directly or transitively) from this
     * one, in every task; the capability itself survives. */
    revoke_subtree(id, 0);

    return 0;
}
