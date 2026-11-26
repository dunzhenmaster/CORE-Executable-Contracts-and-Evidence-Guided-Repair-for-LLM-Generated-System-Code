#include "capability.h"

#include <string.h>

/*
 * Capability-based object manager.
 *
 * Layout
 * ------
 * Fixed tables only: one task table, one blob table (with inline storage),
 * and a per-task capability table. No allocator, no threads, no signals.
 *
 * A capability is a slot in exactly one task's table. It records the blob it
 * designates, its rights, and the identity of the capability it was derived
 * from (parent task, parent slot, parent seq).
 *
 * Handles are opaque tokens encoding (task, slot, seq). `seq` is bumped every
 * time a slot is allocated or invalidated, so a stale handle - one whose
 * capability was revoked, or whose blob was destroyed - never resolves, even
 * if the slot or the blob slot is later reused. Because the task id is part
 * of the token, a handle presented under a different task id is simply a bad
 * handle, even if that task holds a capability in the same slot.
 */

#define CAP_SEQ_BITS   24
#define CAP_SEQ_MASK   ((1UL << CAP_SEQ_BITS) - 1)

struct cap {
    int used;
    unsigned long seq;      /* bumped on allocate and on invalidate */
    int blob;               /* blob slot this capability designates */
    int rights;             /* CAP_READ | CAP_WRITE | CAP_GRANT */
    int p_task;             /* parent identity, or -1 for a creator cap */
    int p_slot;
    unsigned long p_seq;
};

struct cap_task {
    int used;
    struct cap caps[CAP_MAX_CAPS];
};

struct cap_blob {
    int used;
    int owner;              /* task id of the creating task */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct cap_task tasks[CAP_MAX_TASKS];
static struct cap_blob blobs[CAP_MAX_BLOBS];

static int make_handle(int task, int slot, unsigned long seq)
{
    unsigned h = ((unsigned)task << 27) | ((unsigned)slot << 24) |
                 ((unsigned)(seq & CAP_SEQ_MASK));
    return (int)h;
}

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task].used;
}

/* Resolve (task, handle) to the live capability it names, or NULL. */
static struct cap *resolve(int task, int handle)
{
    if (!task_valid(task)) return NULL;
    if (handle < 0) return NULL;

    unsigned h = (unsigned)handle;
    unsigned htask = (h >> 27) & 7u;
    unsigned hslot = (h >> 24) & 7u;
    unsigned hseq = h & 0xFFFFFFu;

    if ((int)htask != task) return NULL;        /* foreign token */
    if (hslot >= (unsigned)CAP_MAX_CAPS) return NULL;

    struct cap *c = &tasks[task].caps[hslot];
    if (!c->used || c->seq != hseq) return NULL; /* free, reused or stale */
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS) return NULL;
    if (!blobs[c->blob].used) return NULL;       /* belt and braces */
    return c;
}

/* Invalidate a slot: any token naming it stops resolving from now on. */
static void cap_clear(struct cap *c)
{
    c->used = 0;
    c->seq = (c->seq + 1) & CAP_SEQ_MASK;
    c->blob = -1;
    c->rights = 0;
    c->p_task = -1;
    c->p_slot = -1;
    c->p_seq = 0;
}

/* Allocate a free capability slot in `task`'s table, or return NULL. */
static struct cap *cap_alloc(int task)
{
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        struct cap *c = &tasks[task].caps[s];
        if (!c->used) {
            c->used = 1;
            c->seq = (c->seq + 1) & CAP_SEQ_MASK;
            c->blob = -1;
            c->rights = 0;
            c->p_task = -1;
            c->p_slot = -1;
            c->p_seq = 0;
            return c;
        }
    }
    return NULL;
}

int cap_init(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        tasks[t].used = 0;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap *c = &tasks[t].caps[s];
            c->used = 0;
            c->seq = 0;
            c->blob = -1;
            c->rights = 0;
            c->p_task = -1;
            c->p_slot = -1;
            c->p_seq = 0;
        }
    }
    for (int b = 0; b < CAP_MAX_BLOBS; b++) {
        blobs[b].used = 0;
        blobs[b].owner = -1;
        blobs[b].size = 0;
    }
    return 0;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used) {
            tasks[t].used = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (!task_valid(task)) return -1;
    if (bytes < 1 || bytes > (unsigned long)CAP_BLOB_BYTES) return -1;

    int b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].used) { b = i; break; }
    }
    if (b < 0) return -1;                        /* -CAP_ENOSPC */

    struct cap *c = cap_alloc(task);
    if (!c) return -1;                           /* -CAP_ENOSPC */

    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;

    c->blob = b;
    c->rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    c->p_task = -1;
    c->p_slot = -1;
    c->p_seq = 0;

    int slot = (int)(c - tasks[task].caps);
    return make_handle(task, slot, c->seq);
}

int cap_blob_destroy(int task, int handle)
{
    struct cap *c = resolve(task, handle);
    if (!c) return -CAP_EINVAL;

    int b = c->blob;
    if (blobs[b].owner != task) return -CAP_EPERM; /* only the owner */

    blobs[b].used = 0;
    blobs[b].owner = -1;
    blobs[b].size = 0;

    /* Every capability on this blob, in every task, dies here; their tokens
     * stay dead even after the blob slot is reused (seq bump in cap_clear). */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used) continue;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap *cc = &tasks[t].caps[s];
            if (cc->used && cc->blob == b) cap_clear(cc);
        }
    }
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct cap *c = resolve(task, handle);
    if (!c) return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    struct cap *c = resolve(task, handle);
    if (!c) return -1;
    return c->rights;
}

static long cap_transfer(int task, int handle, unsigned long off, void *buf,
                         unsigned long len, int is_write)
{
    struct cap *c = resolve(task, handle);
    if (!c) return -CAP_EINVAL;
    if (!(c->rights & (is_write ? CAP_WRITE : CAP_READ))) return -CAP_EPERM;

    struct cap_blob *b = &blobs[c->blob];
    if (off > b->size || len > b->size - off) return -CAP_EFAULT;
    if (len == 0) return 0;                      /* pointer not examined */
    if (!buf) return -CAP_EFAULT;

    if (is_write) memcpy(b->data + off, buf, len);
    else memcpy(buf, b->data + off, len);
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    return cap_transfer(task, handle, off, dst, len, 0);
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    return cap_transfer(task, handle, off, (void *)src, len, 1);
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct cap *c = resolve(task, handle);
    if (!c) return -CAP_EINVAL;
    if (!task_valid(to_task)) return -CAP_EINVAL;

    /* Empty or undefined-bit requests are bad arguments. */
    if (rights == 0 ||
        (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0) return -CAP_EINVAL;

    /* Granting at all needs CAP_GRANT; the request may not exceed the
     * caller's own rights. Both are refusals of authority. */
    if (!(c->rights & CAP_GRANT)) return -CAP_EPERM;
    if ((rights & ~c->rights) != 0) return -CAP_EPERM;

    struct cap *nc = cap_alloc(to_task);
    if (!nc) return -CAP_ENOSPC;

    unsigned h = (unsigned)handle;
    nc->blob = c->blob;
    nc->rights = rights;
    nc->p_task = task;
    nc->p_slot = (int)((h >> 24) & 7u);
    nc->p_seq = (unsigned long)(h & 0xFFFFFFu);

    int slot = (int)(nc - tasks[to_task].caps);
    return make_handle(to_task, slot, nc->seq);
}

int cap_revoke(int task, int handle)
{
    struct cap *x = resolve(task, handle);
    if (!x) return -CAP_EINVAL;

    unsigned h = (unsigned)handle;
    int xs = (int)((h >> 24) & 7u);
    unsigned long xseq = (unsigned long)(h & 0xFFFFFFu);

    /* Collect the identities of every capability derived from x, directly or
     * transitively, by walking parent links to a fixpoint. Identities are
     * (task, slot, seq) triples, so a slot reused later never matches. */
    int mt[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int ms[CAP_MAX_TASKS * CAP_MAX_CAPS];
    unsigned long mq[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int n = 0;

    int changed = 1;
    while (changed) {
        changed = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            if (!tasks[t].used) continue;
            for (int s = 0; s < CAP_MAX_CAPS; s++) {
                struct cap *cc = &tasks[t].caps[s];
                if (!cc->used) continue;
                if (t == task && s == xs) continue;   /* x itself survives */

                int pt = cc->p_task;
                if (pt < 0) continue;

                int match = (pt == task && cc->p_slot == xs &&
                             cc->p_seq == xseq);
                for (int i = 0; !match && i < n; i++) {
                    match = (mt[i] == pt && ms[i] == cc->p_slot &&
                             mq[i] == cc->p_seq);
                }
                if (!match) continue;

                int dup = 0;
                for (int i = 0; i < n; i++) {
                    if (mt[i] == t && ms[i] == s && mq[i] == cc->seq) {
                        dup = 1;
                        break;
                    }
                }
                if (!dup && n < CAP_MAX_TASKS * CAP_MAX_CAPS) {
                    mt[n] = t;
                    ms[n] = s;
                    mq[n] = cc->seq;
                    n++;
                    changed = 1;
                }
            }
        }
    }

    for (int i = 0; i < n; i++) cap_clear(&tasks[mt[i]].caps[ms[i]]);
    return 0;
}
