#include "capability.h"

#include <string.h>

/*
 * Capability-based object manager.
 *
 * Bookkeeping lives entirely in fixed static tables. Handles are opaque,
 * globally unique tokens (monotonically increasing): a handle value is never
 * reused, so an invalidated capability's handle can never accidentally match
 * a later capability, even after its slot is recycled.
 */

typedef struct {
    int in_use;
    int handle;         /* unique token of the live capability */
    int blob;           /* owning blob table index */
    int rights;         /* CAP_READ | CAP_WRITE | CAP_GRANT */
    int parent_handle;  /* handle of the capability this was derived from, 0 if none */
} cap_slot;

typedef struct {
    int in_use;
    int owner;          /* task id of the blob's owner */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_slot;

static int tasks[CAP_MAX_TASKS];
static cap_slot caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static blob_slot blobs[CAP_MAX_BLOBS];

/* Handle generator. Never reset: stale handles stay stale across cap_init(). */
static int next_handle = 1;

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

static int task_valid(int t)
{
    return t >= 0 && t < CAP_MAX_TASKS && tasks[t];
}

static cap_slot *lookup_cap(int task, int handle)
{
    int s;

    if (!task_valid(task))
        return NULL;
    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (caps[task][s].in_use && caps[task][s].handle == handle)
            return &caps[task][s];
    }
    return NULL;
}

/* Find a live capability by its globally unique handle. */
static cap_slot *lookup_global(int handle)
{
    int t, s;

    if (handle <= 0)
        return NULL;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t])
            continue;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].in_use && caps[t][s].handle == handle)
                return &caps[t][s];
        }
    }
    return NULL;
}

static int free_cap_index(int task)
{
    int s;

    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!caps[task][s].in_use)
            return s;
    }
    return -1;
}

static int free_blob_index(void)
{
    int b;

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!blobs[b].in_use)
            return b;
    }
    return -1;
}

static void clear_cap(cap_slot *c)
{
    c->in_use = 0;
    c->handle = 0;
    c->blob = 0;
    c->rights = 0;
    c->parent_handle = 0;
}

static int new_handle(void)
{
    return next_handle++;
}

int cap_init(void)
{
    int t, s, b;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        tasks[t] = 0;
        for (s = 0; s < CAP_MAX_CAPS; s++)
            clear_cap(&caps[t][s]);
    }
    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        blobs[b].in_use = 0;
        blobs[b].owner = -1;
        blobs[b].size = 0;
        memset(blobs[b].data, 0, sizeof(blobs[b].data));
    }
    return 0;
}

int cap_task_create(void)
{
    int t, s;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t]) {
            tasks[t] = 1;
            for (s = 0; s < CAP_MAX_CAPS; s++)
                clear_cap(&caps[t][s]);
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int bi, ci, h;

    if (!task_valid(task))
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    /* Locate both resources first: no partial state on failure. */
    bi = free_blob_index();
    ci = free_cap_index(task);
    if (bi < 0 || ci < 0)
        return -1;

    h = new_handle();

    blobs[bi].in_use = 1;
    blobs[bi].owner = task;
    blobs[bi].size = bytes;
    memset(blobs[bi].data, 0, sizeof(blobs[bi].data));

    caps[task][ci].in_use = 1;
    caps[task][ci].handle = h;
    caps[task][ci].blob = bi;
    caps[task][ci].rights = ALL_RIGHTS;
    caps[task][ci].parent_handle = 0;

    return h;
}

int cap_blob_destroy(int task, int handle)
{
    cap_slot *c;
    int bi, t, s;

    c = lookup_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;

    bi = c->blob;
    if (!blobs[bi].in_use)
        return -CAP_EINVAL;
    if (blobs[bi].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t])
            continue;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].in_use && caps[t][s].blob == bi)
                clear_cap(&caps[t][s]);
        }
    }

    blobs[bi].in_use = 0;
    blobs[bi].owner = -1;
    blobs[bi].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_slot *c = lookup_cap(task, handle);

    if (c == NULL)
        return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_slot *c = lookup_cap(task, handle);

    if (c == NULL)
        return -1;
    return c->rights;
}

/* Common range validation. Returns 0 if the range is usable. */
static int range_ok(const cap_slot *c, unsigned long off, unsigned long len)
{
    unsigned long size = blobs[c->blob].size;

    /* off <= size, and off + len <= size (overflow-safe). */
    if (off > size)
        return 0;
    if (len > size - off)
        return 0;
    return 1;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    cap_slot *c = lookup_cap(task, handle);

    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    if (!range_ok(c, off, len))
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, blobs[c->blob].data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    cap_slot *c = lookup_cap(task, handle);

    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    if (!range_ok(c, off, len))
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(blobs[c->blob].data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_slot *c;
    int ci, h;

    c = lookup_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;
    if (!task_valid(to_task))
        return -CAP_EINVAL;
    /* Empty rights or undefined bits are bad arguments. */
    if (rights == 0 || (rights & ~ALL_RIGHTS) != 0)
        return -CAP_EINVAL;

    /* Refusals of authority. */
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    ci = free_cap_index(to_task);
    if (ci < 0)
        return -CAP_ENOSPC;

    h = new_handle();

    caps[to_task][ci].in_use = 1;
    caps[to_task][ci].handle = h;
    caps[to_task][ci].blob = c->blob;
    caps[to_task][ci].rights = rights;
    caps[to_task][ci].parent_handle = c->handle;

    return h;
}

int cap_revoke(int task, int handle)
{
    cap_slot *target;
    int th;
    int victims[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int nv = 0;
    int t, s, i;
    int max_depth = CAP_MAX_TASKS * CAP_MAX_CAPS + 1;

    target = lookup_cap(task, handle);
    if (target == NULL)
        return -CAP_EINVAL;

    th = target->handle;

    /*
     * Two passes: collect all live capabilities whose ancestry chain reaches
     * the target (the target itself is excluded), then invalidate them. The
     * table is unmodified during the walk, so ancestor links stay intact.
     */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t])
            continue;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            cap_slot *c = &caps[t][s];
            int ph, depth, hit;

            if (!c->in_use || c == target)
                continue;

            ph = c->parent_handle;
            depth = 0;
            hit = 0;
            while (ph != 0 && depth < max_depth) {
                cap_slot *p;

                if (ph == th) {
                    hit = 1;
                    break;
                }
                p = lookup_global(ph);
                if (p == NULL)
                    break;
                ph = p->parent_handle;
                depth++;
            }
            if (hit)
                victims[nv++] = t * CAP_MAX_CAPS + s;
        }
    }

    for (i = 0; i < nv; i++) {
        t = victims[i] / CAP_MAX_CAPS;
        s = victims[i] % CAP_MAX_CAPS;
        clear_cap(&caps[t][s]);
    }

    return 0;
}
