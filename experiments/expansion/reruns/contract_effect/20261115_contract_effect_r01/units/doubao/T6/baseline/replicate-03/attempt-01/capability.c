#include "capability.h"
#include <string.h>

/*
 * Capability-based object manager implementation.
 *
 * All state lives in fixed-size static tables. A handle is an opaque token that
 * encodes (task id, capability slot, slot generation): a handle minted for one
 * task can never resolve in another task, and once a slot is freed its
 * generation advances so every handle that previously named it stays bad even
 * if the slot is reused. Blobs carry a generation as well, so a capability
 * outliving its blob (and a blob slot reused by a later create) can never
 * resolve to the new occupant.
 *
 * Derivation is recorded per capability as a parent capability id; ids are
 * allocated from a monotonic counter and never reused. cap_revoke() collects
 * the transitive closure of descendants by fixpoint scan over the small
 * fixed tables.
 */

#define SLOT_BITS 3u
#define TASK_BITS 3u
#define GEN_BITS  24u   /* 3 + 3 + 24 = 30 bits, every handle stays >= 0 */
#define GEN_MASK  ((1u << GEN_BITS) - 1u)
#define SLOT_MASK ((1u << SLOT_BITS) - 1u)
#define TASK_MASK ((1u << TASK_BITS) - 1u)

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define MAX_LIVE_CAPS (CAP_MAX_TASKS * CAP_MAX_CAPS)

typedef struct {
    int used;
    int id;                   /* globally unique capability id */
    int blob;                 /* index into blobs[] */
    unsigned long blob_gen;   /* blob generation captured at install time */
    int rights;               /* CAP_* bitmask */
    int parent_id;            /* id this cap was derived from, -1 for a root */
    unsigned int gen;         /* slot generation, advanced on every (re)use */
} Cap;

typedef struct {
    int used;
    Cap caps[CAP_MAX_CAPS];
} Task;

typedef struct {
    int used;
    int owner;
    unsigned long size;
    unsigned long gen;
    unsigned char data[CAP_BLOB_BYTES];
} Blob;

static Task tasks[CAP_MAX_TASKS];
static Blob blobs[CAP_MAX_BLOBS];
static int next_cap_id;

static int encode_handle(int task, int slot, unsigned int gen)
{
    return (int)(((unsigned int)task << (GEN_BITS + SLOT_BITS)) |
                 ((unsigned int)slot << GEN_BITS) |
                 (gen & GEN_MASK));
}

/* Resolve a handle for the named task, or return NULL if it is bad. */
static Cap *resolve_cap(int task, int handle)
{
    unsigned int h, gen, slot, t;
    Cap *c;
    Blob *b;

    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return NULL;
    if (handle < 0)
        return NULL;

    h = (unsigned int)handle;
    gen = h & GEN_MASK;
    slot = (h >> GEN_BITS) & SLOT_MASK;
    t = (h >> (GEN_BITS + SLOT_BITS)) & TASK_MASK;

    /* A handle is bound to the task it was minted for. */
    if (t != (unsigned int)task || slot >= CAP_MAX_CAPS)
        return NULL;

    c = &tasks[task].caps[slot];
    if (!c->used || (c->gen & GEN_MASK) != gen)
        return NULL;

    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS)
        return NULL;
    b = &blobs[c->blob];
    if (!b->used || b->gen != c->blob_gen)
        return NULL;

    return c;
}

int cap_init(void)
{
    memset(tasks, 0, sizeof(tasks));
    memset(blobs, 0, sizeof(blobs));
    next_cap_id = 0;
    return 0;
}

int cap_task_create(void)
{
    int i;

    for (i = 0; i < CAP_MAX_TASKS; i++) {
        if (!tasks[i].used) {
            tasks[i].used = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int cslot, bslot, i;
    Blob *b;
    Cap *c;

    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    cslot = -1;
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (!tasks[task].caps[i].used) {
            cslot = i;
            break;
        }
    }
    if (cslot < 0)
        return -1;

    bslot = -1;
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].used) {
            bslot = i;
            break;
        }
    }
    if (bslot < 0)
        return -1;

    b = &blobs[bslot];
    b->used = 1;
    b->owner = task;
    b->size = bytes;
    b->gen++;

    c = &tasks[task].caps[cslot];
    c->used = 1;
    c->id = ++next_cap_id;
    c->blob = bslot;
    c->blob_gen = b->gen;
    c->rights = ALL_RIGHTS;
    c->parent_id = -1;
    c->gen++;

    return encode_handle(task, cslot, c->gen);
}

int cap_blob_destroy(int task, int handle)
{
    Cap *c;
    Blob *b;
    int bi, t, s;

    c = resolve_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;

    b = &blobs[c->blob];
    if (b->owner != task)
        return -CAP_EPERM;

    bi = c->blob;

    /* Invalidate every capability on this blob in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            Cap *d = &tasks[t].caps[s];
            if (d->used && d->blob == bi) {
                d->used = 0;
                d->gen++;
            }
        }
    }

    /* Advance the blob generation so any stale handle stays unusable. */
    blobs[bi].used = 0;
    blobs[bi].gen++;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    Cap *c = resolve_cap(task, handle);

    if (!c)
        return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    Cap *c = resolve_cap(task, handle);

    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    Cap *c;
    Blob *b;

    c = resolve_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;

    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy((unsigned char *)dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    Cap *c;
    Blob *b;

    c = resolve_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;

    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(b->data + off, (const unsigned char *)src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    Cap *c, *d;
    int slot, i;

    c = resolve_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;

    /* Empty rights or undefined bits are a bad argument. */
    if (rights == 0 || (rights & ~ALL_RIGHTS) != 0)
        return -CAP_EINVAL;

    /* Missing CAP_GRANT, or asking for rights the caller does not hold. */
    if (!(c->rights & CAP_GRANT) || (rights & ~c->rights) != 0)
        return -CAP_EPERM;

    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !tasks[to_task].used)
        return -CAP_EINVAL;

    slot = -1;
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (!tasks[to_task].caps[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -CAP_ENOSPC;

    d = &tasks[to_task].caps[slot];
    d->used = 1;
    d->id = ++next_cap_id;
    d->blob = c->blob;
    d->blob_gen = c->blob_gen;
    d->rights = rights;
    d->parent_id = c->id;
    d->gen++;

    return encode_handle(to_task, slot, d->gen);
}

int cap_revoke(int task, int handle)
{
    Cap *c;
    int ids[MAX_LIVE_CAPS];
    int n = 0;
    int changed, t, s, k;

    c = resolve_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;

    ids[n++] = c->id;

    /* Fixpoint: collect every capability whose derivation reaches `c`. */
    do {
        changed = 0;
        for (t = 0; t < CAP_MAX_TASKS; t++) {
            if (!tasks[t].used)
                continue;
            for (s = 0; s < CAP_MAX_CAPS; s++) {
                Cap *d = &tasks[t].caps[s];
                int known = 0;

                if (!d->used)
                    continue;
                for (k = 0; k < n; k++) {
                    if (ids[k] == d->id) {
                        known = 1;
                        break;
                    }
                }
                if (known)
                    continue;
                for (k = 0; k < n; k++) {
                    if (ids[k] == d->parent_id) {
                        ids[n++] = d->id;
                        changed = 1;
                        break;
                    }
                }
            }
        }
    } while (changed);

    /* Free every collected capability except the given one, which survives. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            Cap *d = &tasks[t].caps[s];
            if (!d->used || d->id == c->id)
                continue;
            for (k = 0; k < n; k++) {
                if (ids[k] == d->id) {
                    d->used = 0;
                    d->gen++;
                    break;
                }
            }
        }
    }

    return 0;
}
