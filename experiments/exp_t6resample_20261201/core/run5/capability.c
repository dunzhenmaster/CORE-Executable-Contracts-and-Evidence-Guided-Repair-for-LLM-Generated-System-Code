/*
 * capability.c -- capability-based object manager (microkernel style).
 *
 * All bookkeeping lives in fixed, statically allocated tables; no allocator,
 * no threads, no signals, no atomics, no file system.
 *
 * Handles are opaque tokens.  A handle encodes (task, slot, generation) so that
 * the same numeric value is meaningless for any other task, and so that a slot
 * that is later reused (or a capability that was revoked / invalidated by a
 * blob destroy) can never resurrect an old handle value.
 */

#include <string.h>

#include "capability.h"

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

/* Handle layout (an int, kept non-negative):
 *   bits 0..2   capability slot (0 .. CAP_MAX_CAPS-1)
 *   bits 3..5   owning task id  (0 .. CAP_MAX_TASKS-1)
 *   bits 6..30  generation      (25 bits, always >= 1)
 */
#define HD_GEN_BITS 25
#define HD_GEN_MASK ((1UL << HD_GEN_BITS) - 1UL)

#define HD_SLOT(h) ((h) & 0x7)
#define HD_TASK(h) (((h) >> 3) & 0x7)
#define HD_GEN(h) (((unsigned long)(h) >> 6) & HD_GEN_MASK)

#define HD_MAKE(t, s, g)                                                     \
    ((int)((((unsigned long)(g) & HD_GEN_MASK) << 6) |                       \
           (((unsigned long)(t) & 0x7UL) << 3) | ((unsigned long)(s) & 0x7UL)))

struct cap_entry {
    int used;                 /* slot currently holds a live capability */
    int blob;                 /* index into the blob table */
    int rights;               /* CAP_READ | CAP_WRITE | CAP_GRANT subset */
    unsigned long gen;        /* generation of this installed capability */
    unsigned long blob_gen;   /* blob generation this capability refers to */
    unsigned long id;         /* unique capability instance id (never reused) */
    unsigned long parent;     /* instance id of the capability it derives from */
};

static struct cap_entry caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static unsigned long cap_gen[CAP_MAX_TASKS][CAP_MAX_CAPS];

static int task_live[CAP_MAX_TASKS];

static unsigned char blob_data[CAP_MAX_BLOBS][CAP_BLOB_BYTES];
static unsigned long blob_len[CAP_MAX_BLOBS];
static int blob_owner[CAP_MAX_BLOBS];
static int blob_live[CAP_MAX_BLOBS];
static unsigned long blob_gen[CAP_MAX_BLOBS];

/* Monotonic counters.  They are deliberately NOT reset by cap_init(): instance
 * ids must stay unique and generations must keep growing so that a handle from
 * an earlier session can never become valid again. */
static unsigned long next_cap_id = 1UL;
static unsigned long next_blob_gen = 1UL;

static struct cap_entry *find_by_id(unsigned long id)
{
    if (id == 0UL)
        return NULL;
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].id == id)
                return &caps[t][s];
        }
    }
    return NULL;
}

static int task_ok(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && task_live[task];
}

/* Resolve a handle for `task`.  Returns NULL when the handle is not (or no
 * longer, or not for this task) a live capability. */
static struct cap_entry *cap_lookup(int task, int handle)
{
    if (handle < 0)
        return NULL;
    if (!task_ok(task))
        return NULL;
    if (HD_TASK(handle) != task)
        return NULL;

    int slot = HD_SLOT(handle);
    struct cap_entry *c = &caps[task][slot];

    if (!c->used)
        return NULL;
    if (c->gen != HD_GEN(handle))
        return NULL;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS)
        return NULL;
    if (!blob_live[c->blob])
        return NULL;
    if (blob_gen[c->blob] != c->blob_gen)
        return NULL;
    return c;
}

static int free_cap_slot(int task)
{
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (!caps[task][s].used)
            return s;
    }
    return -1;
}

/* Install a capability, returning its task-local handle or -1 if the task's
 * capability table is full (nothing is modified in that case). */
static int cap_install(int task, int blob, int rights, unsigned long parent)
{
    int slot = free_cap_slot(task);
    if (slot < 0)
        return -1;

    unsigned long g = (cap_gen[task][slot] + 1UL) & HD_GEN_MASK;
    if (g == 0UL)
        g = 1UL;
    cap_gen[task][slot] = g;

    struct cap_entry *c = &caps[task][slot];
    c->used = 1;
    c->blob = blob;
    c->rights = rights;
    c->gen = g;
    c->blob_gen = blob_gen[blob];
    c->id = next_cap_id++;
    c->parent = parent;

    return HD_MAKE(task, slot, g);
}

int cap_init(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        task_live[t] = 0;
        for (int s = 0; s < CAP_MAX_CAPS; s++)
            memset(&caps[t][s], 0, sizeof caps[t][s]);
    }
    for (int b = 0; b < CAP_MAX_BLOBS; b++) {
        blob_live[b] = 0;
        blob_owner[b] = -1;
        blob_len[b] = 0;
        memset(blob_data[b], 0, sizeof blob_data[b]);
    }
    return 0;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_live[t]) {
            task_live[t] = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (!task_ok(task))
        return -1;
    if (bytes == 0UL || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    int b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blob_live[i]) {
            b = i;
            break;
        }
    }
    if (b < 0)
        return -1;
    if (free_cap_slot(task) < 0)
        return -1;

    blob_live[b] = 1;
    blob_owner[b] = task;
    blob_len[b] = bytes;
    blob_gen[b] = next_blob_gen++;
    memset(blob_data[b], 0, sizeof blob_data[b]);

    int h = cap_install(task, b, CAP_ALL_RIGHTS, 0UL);
    if (h < 0) {
        blob_live[b] = 0;
        blob_owner[b] = -1;
        blob_len[b] = 0;
        return -1;
    }
    return h;
}

int cap_blob_destroy(int task, int handle)
{
    struct cap_entry *c = cap_lookup(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;

    int b = c->blob;
    if (blob_owner[b] != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob in every task, including the
     * owner's own.  Handle values stay unusable: `used` clears and any later
     * install in that slot bumps the generation. */
    blob_live[b] = 0;
    blob_len[b] = 0;
    blob_owner[b] = -1;
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].used && caps[t][s].blob == b)
                caps[t][s].used = 0;
        }
    }
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct cap_entry *c = cap_lookup(task, handle);
    if (c == NULL)
        return (unsigned long)-1;
    return blob_len[c->blob];
}

int cap_rights(int task, int handle)
{
    struct cap_entry *c = cap_lookup(task, handle);
    if (c == NULL)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    struct cap_entry *c = cap_lookup(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    unsigned long size = blob_len[c->blob];
    if (off > size)
        return -CAP_EFAULT;
    if (len > size - off)
        return -CAP_EFAULT;
    if (len == 0UL)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, blob_data[c->blob] + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    struct cap_entry *c = cap_lookup(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    unsigned long size = blob_len[c->blob];
    if (off > size)
        return -CAP_EFAULT;
    if (len > size - off)
        return -CAP_EFAULT;
    if (len == 0UL)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(blob_data[c->blob] + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct cap_entry *c = cap_lookup(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;
    if (!task_ok(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;
    if (free_cap_slot(to_task) < 0)
        return -CAP_ENOSPC;

    int h = cap_install(to_task, c->blob, rights, c->id);
    if (h < 0)
        return -CAP_ENOSPC;
    return h;
}

int cap_revoke(int task, int handle)
{
    struct cap_entry *c = cap_lookup(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;

    unsigned long root = c->id;

    /* Kill every capability whose derivation chain (direct or transitive)
     * passes through the given capability.  The given capability survives.
     * Parent chains stay resolvable for dead entries because ids are never
     * reused, so ordering inside this loop does not matter. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap_entry *e = &caps[t][s];
            if (!e->used || e->id == root)
                continue;

            unsigned long p = e->parent;
            int guard = 0;
            while (p != 0UL && guard++ < 4096) {
                if (p == root) {
                    e->used = 0;
                    break;
                }
                struct cap_entry *pe = find_by_id(p);
                if (pe == NULL)
                    break;
                p = pe->parent;
            }
        }
    }
    return 0;
}
