#include "capability.h"

#include <string.h>

/*
 * Bookkeeping layout
 * ------------------
 * - tasks[]: which task ids are in use.
 * - blobs[]: byte buffers, each owned by the task that created it.
 * - caps[][]: per-task capability slots. A slot references a record in the
 *   global recs[] pool and carries a per-slot generation counter, so a handle
 *   (slot + generation) that was ever handed out becomes permanently invalid
 *   once the slot is invalidated or reallocated.
 * - recs[]: one record per live capability. Each record names the blob it
 *   designates, its rights, and its parent record (the capability it was
 *   derived from via cap_grant). Root capabilities (from cap_blob_create)
 *   have parent -1. A live record is never freed while referenced, so parent
 *   chains never dangle; revocation walks them to find transitive
 *   descendants.
 */

#define CAP_MAX_RECS (CAP_MAX_TASKS * CAP_MAX_CAPS)

typedef struct {
    int      used;
    int      owner;                 /* owning task id */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_t;

typedef struct {
    int used;
    int blob;                       /* blob slot, or -1 when free */
    int rights;
    int parent;                     /* parent record index, or -1 */
} rec_t;

typedef struct {
    int used;
    unsigned int gen;               /* == g_slot_gen[slot]; bumped on every (re)allocation */
    int      rec;                   /* record index, or -1 */
} cap_slot_t;

static int           g_tasks[CAP_MAX_TASKS];
static blob_t        g_blobs[CAP_MAX_BLOBS];
static cap_slot_t    g_caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static rec_t         g_recs[CAP_MAX_RECS];
static int           g_free_recs[CAP_MAX_RECS];
static int           g_free_rec_top;
static unsigned int  g_slot_gen[CAP_MAX_CAPS];  /* global per-slot generation */

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_tasks[task];
}

/* Encode/decode opaque handles: low bits are the slot, high bits the
 * per-slot generation. A stale generation can never match again. */
#define CAP_SLOT_MASK (CAP_MAX_CAPS - 1)

static int handle_slot(int handle)
{
    return handle & CAP_SLOT_MASK;
}

static int handle_gen(int handle)
{
    return handle >> 3;             /* CAP_MAX_CAPS == 8 */
}

static int handle_make(int slot, unsigned int gen)
{
    return (int)((gen << 3) | (unsigned int)slot);
}

static int rec_alloc(void)
{
    if (g_free_rec_top <= 0)
        return -1;
    return g_free_recs[--g_free_rec_top];
}

static void rec_free(int r)
{
    g_free_recs[g_free_rec_top++] = r;
}

/* Validate a handle for a task: returns the slot index, or -1. */
static int slot_lookup(int task, int handle)
{
    int slot;
    cap_slot_t *s;

    if (!task_valid(task) || handle < 0)
        return -1;
    slot = handle_slot(handle);
    if (slot < 0 || slot >= CAP_MAX_CAPS)
        return -1;
    s = &g_caps[task][slot];
    if (!s->used || s->gen != (unsigned int)handle_gen(handle) || s->rec < 0)
        return -1;
    return slot;
}

/* Is record `r` a strict descendant of record `root` (parent-chain walk)? */
static int is_descendant(int r, int root)
{
    int p = g_recs[r].parent;
    while (p >= 0) {
        if (p == root)
            return 1;
        p = g_recs[p].parent;
    }
    return 0;
}

/* Invalidate the capability held in (task, slot): bump the slot generation
 * (permanently invalidating every outstanding handle) and free its record.
 * Callers must only invalidate capabilities whose descendants, if any, have
 * already been invalidated (revocation and destroy do this). */
static void slot_invalidate(int task, int slot)
{
    cap_slot_t *s = &g_caps[task][slot];

    if (!s->used)
        return;
    s->used = 0;
    s->gen = ++g_slot_gen[slot];
    if (s->rec >= 0) {
        g_recs[s->rec].used = 0;
        g_recs[s->rec].blob = -1;
        g_recs[s->rec].parent = -1;
        rec_free(s->rec);
        s->rec = -1;
    }
}

int cap_init(void)
{
    int i, j;

    for (i = 0; i < CAP_MAX_TASKS; i++)
        g_tasks[i] = 0;
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        g_blobs[i].used = 0;
        g_blobs[i].owner = -1;
        g_blobs[i].size = 0;
    }
    for (i = 0; i < CAP_MAX_TASKS; i++)
        for (j = 0; j < CAP_MAX_CAPS; j++) {
            g_caps[i][j].used = 0;
            g_caps[i][j].gen = 0;
            g_caps[i][j].rec = -1;
        }
    for (i = 0; i < CAP_MAX_CAPS; i++)
        g_slot_gen[i] = 0;
    for (i = 0; i < CAP_MAX_RECS; i++) {
        g_recs[i].used = 0;
        g_recs[i].blob = -1;
        g_recs[i].rights = 0;
        g_recs[i].parent = -1;
        g_free_recs[i] = CAP_MAX_RECS - 1 - i;
    }
    g_free_rec_top = CAP_MAX_RECS;
    return 0;
}

int cap_task_create(void)
{
    int i;

    for (i = 0; i < CAP_MAX_TASKS; i++) {
        if (!g_tasks[i]) {
            g_tasks[i] = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b, slot, r;

    if (!task_valid(task) || bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++)
        if (!g_blobs[b].used)
            break;
    if (b >= CAP_MAX_BLOBS)
        return -1;

    for (slot = 0; slot < CAP_MAX_CAPS; slot++)
        if (!g_caps[task][slot].used)
            break;
    if (slot >= CAP_MAX_CAPS)
        return -1;

    r = rec_alloc();
    if (r < 0)
        return -1;

    g_blobs[b].used = 1;
    g_blobs[b].owner = task;
    g_blobs[b].size = bytes;

    g_recs[r].used = 1;
    g_recs[r].blob = b;
    g_recs[r].rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    g_recs[r].parent = -1;

    g_caps[task][slot].used = 1;
    g_caps[task][slot].gen = ++g_slot_gen[slot];
    g_caps[task][slot].rec = r;

    return handle_make(slot, g_caps[task][slot].gen);
}

int cap_blob_destroy(int task, int handle)
{
    int slot, r, b, t, s;

    slot = slot_lookup(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    r = g_caps[task][slot].rec;
    b = g_recs[r].blob;
    if (g_blobs[b].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob, in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t])
            continue;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (g_caps[t][s].used && g_caps[t][s].rec >= 0 &&
                g_recs[g_caps[t][s].rec].blob == b)
                slot_invalidate(t, s);
        }
    }

    g_blobs[b].used = 0;
    g_blobs[b].owner = -1;
    g_blobs[b].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int slot, r;

    slot = slot_lookup(task, handle);
    if (slot < 0)
        return (unsigned long)-1;
    r = g_caps[task][slot].rec;
    return g_blobs[g_recs[r].blob].size;
}

int cap_rights(int task, int handle)
{
    int slot, r;

    slot = slot_lookup(task, handle);
    if (slot < 0)
        return -1;
    r = g_caps[task][slot].rec;
    return g_recs[r].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int slot, r, b;
    unsigned long size;

    slot = slot_lookup(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    r = g_caps[task][slot].rec;
    if (!(g_recs[r].rights & CAP_READ))
        return -CAP_EPERM;

    b = g_recs[r].blob;
    size = g_blobs[b].size;
    /* Range rule comes before the zero-length short-circuit. */
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, g_blobs[b].data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    int slot, r, b;
    unsigned long size;

    slot = slot_lookup(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    r = g_caps[task][slot].rec;
    if (!(g_recs[r].rights & CAP_WRITE))
        return -CAP_EPERM;

    b = g_recs[r].blob;
    size = g_blobs[b].size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(g_blobs[b].data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int slot, r, tslot, tr;

    slot = slot_lookup(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    if (!task_valid(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;

    r = g_caps[task][slot].rec;
    if (!(g_recs[r].rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~g_recs[r].rights) != 0)
        return -CAP_EPERM;

    for (tslot = 0; tslot < CAP_MAX_CAPS; tslot++)
        if (!g_caps[to_task][tslot].used)
            break;
    if (tslot >= CAP_MAX_CAPS)
        return -CAP_ENOSPC;

    tr = rec_alloc();
    if (tr < 0)
        return -CAP_ENOSPC;

    g_recs[tr].used = 1;
    g_recs[tr].blob = g_recs[r].blob;
    g_recs[tr].rights = rights;
    g_recs[tr].parent = r;

    g_caps[to_task][tslot].used = 1;
    g_caps[to_task][tslot].gen = ++g_slot_gen[tslot];
    g_caps[to_task][tslot].rec = tr;

    return handle_make(tslot, g_caps[to_task][tslot].gen);
}

int cap_revoke(int task, int handle)
{
    int slot, r, t, s;
    int victims_t[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int victims_s[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int nvictims = 0;

    slot = slot_lookup(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    r = g_caps[task][slot].rec;

    /* First pass: collect every capability derived (transitively) from r,
     * in every task, before invalidating any. Invalidation frees records and
     * cuts parent links, which would break the descendant walk mid-scan. The
     * given capability itself survives. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t])
            continue;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            int cr;
            if (!g_caps[t][s].used || g_caps[t][s].rec < 0)
                continue;
            cr = g_caps[t][s].rec;
            if (cr != r && is_descendant(cr, r)) {
                victims_t[nvictims] = t;
                victims_s[nvictims] = s;
                nvictims++;
            }
        }
    }
    for (t = 0; t < nvictims; t++)
        slot_invalidate(victims_t[t], victims_s[t]);
    return 0;
}
