/*
 * capability.c -- capability-based object manager (microkernel style).
 *
 * Self-contained: all bookkeeping lives in fixed static tables, no dynamic
 * allocation, no threads, no signals, no file system access.
 *
 * Handle representation
 * ---------------------
 * A handle encodes both a slot index and a generation ("serial") of the
 * capability that occupied that slot when the handle was produced:
 *
 *     handle = (serial << SLOT_BITS) | slot
 *
 * Every time a slot is (re)populated it receives a fresh, strictly increasing
 * serial.  A handle is only accepted if the slot is currently in use *and* its
 * serial matches the one baked into the handle.  Consequently a handle stays
 * dead forever once its capability is invalidated or revoked, even if the same
 * slot (or the same blob slot) is reused later.
 */

#include "capability.h"

#include <string.h>

#define SLOT_BITS     3
#define SLOT_MASK     ((1 << SLOT_BITS) - 1)
#define SERIAL_BITS   26
#define SERIAL_MASK   ((1u << SERIAL_BITS) - 1)

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

typedef struct {
    int           used;
    int           blob;         /* blob index this capability designates */
    int           rights;       /* CAP_* bitmask */
    unsigned long serial;       /* generation of this slot's occupant */
    int           parent_task;  /* derivation parent, -1 for a root cap */
    int           parent_slot;
} cap_entry;

static cap_entry caps[CAP_MAX_TASKS][CAP_MAX_CAPS];

static int           task_used[CAP_MAX_TASKS];

static unsigned char blob_data[CAP_MAX_BLOBS][CAP_BLOB_BYTES];
static unsigned long blob_size[CAP_MAX_BLOBS];
static int           blob_owner[CAP_MAX_BLOBS];
static int           blob_used[CAP_MAX_BLOBS];

static unsigned long next_serial;

/* ------------------------------------------------------------------ */

static unsigned long alloc_serial(void)
{
    next_serial++;
    next_serial &= SERIAL_MASK;
    if (next_serial == 0)
        next_serial = 1;
    return next_serial;
}

static int make_handle(int slot, unsigned long serial)
{
    return (int)(((serial & SERIAL_MASK) << SLOT_BITS) | (unsigned long)slot);
}

static int valid_task(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && task_used[task];
}

static void free_cap(int task, int slot)
{
    cap_entry *c = &caps[task][slot];
    c->used        = 0;
    c->blob        = -1;
    c->rights      = 0;
    c->parent_task = -1;
    c->parent_slot = -1;
    /* the stale serial is left in place; a later install overwrites it with a
     * fresh one so any handle minted for the old occupant stays invalid. */
}

/* Resolve a handle into the calling task's table.  Returns NULL when the handle
 * is not a live capability (bad slot, stale generation, dead blob). */
static cap_entry *resolve_cap(int task, int handle, int *out_slot)
{
    int slot;
    unsigned long serial;
    cap_entry *c;

    if (handle < 0)
        return NULL;
    if (!valid_task(task))
        return NULL;

    slot   = (int)((unsigned long)handle & SLOT_MASK);
    serial = (unsigned long)handle >> SLOT_BITS;

    if (slot < 0 || slot >= CAP_MAX_CAPS)
        return NULL;
    if (serial == 0) /* never assigned */
        return NULL;

    c = &caps[task][slot];
    if (!c->used || c->serial != serial)
        return NULL;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS || !blob_used[c->blob])
        return NULL;

    if (out_slot)
        *out_slot = slot;
    return c;
}

/* Does the capability (t, i) descend from the node (root_task, root_slot)?
 * Walk the parent chain; the chain is always intact because a capability is
 * only ever removed together with all of its descendants. */
static int is_descendant(int t, int i, int root_task, int root_slot)
{
    int ct = caps[t][i].parent_task;
    int cs = caps[t][i].parent_slot;
    int guard = CAP_MAX_TASKS * CAP_MAX_CAPS + 2;

    while (guard-- > 0) {
        if (ct < 0 || cs < 0 || ct >= CAP_MAX_TASKS || cs >= CAP_MAX_CAPS)
            return 0;
        if (ct == root_task && cs == root_slot)
            return 1;
        if (!caps[ct][cs].used)
            return 0;
        {
            int nt = caps[ct][cs].parent_task;
            int ns = caps[ct][cs].parent_slot;
            ct = nt;
            cs = ns;
        }
    }
    return 0;
}

static int find_free_cap_slot(int task)
{
    int i;
    for (i = 0; i < CAP_MAX_CAPS; i++)
        if (!caps[task][i].used)
            return i;
    return -1;
}

static int install_cap(int task, int slot, int blob, int rights,
                       int parent_task, int parent_slot)
{
    cap_entry *c = &caps[task][slot];
    unsigned long s = alloc_serial();

    c->used        = 1;
    c->blob        = blob;
    c->rights      = rights;
    c->serial      = s;
    c->parent_task = parent_task;
    c->parent_slot = parent_slot;
    return make_handle(slot, s);
}

/* ------------------------------------------------------------------ */

int cap_init(void)
{
    int t, i, b;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        task_used[t] = 0;
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            caps[t][i].used        = 0;
            caps[t][i].blob        = -1;
            caps[t][i].rights      = 0;
            caps[t][i].serial      = 0;
            caps[t][i].parent_task = -1;
            caps[t][i].parent_slot = -1;
        }
    }
    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        blob_used[b]  = 0;
        blob_size[b]  = 0;
        blob_owner[b] = -1;
        memset(blob_data[b], 0, CAP_BLOB_BYTES);
    }
    next_serial = 0;
    return 0;
}

int cap_task_create(void)
{
    int t;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_used[t]) {
            task_used[t] = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b, slot;

    if (!valid_task(task))
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++)
        if (!blob_used[b])
            break;
    if (b == CAP_MAX_BLOBS)
        return -1;

    slot = find_free_cap_slot(task);
    if (slot < 0)
        return -1;

    blob_used[b]  = 1;
    blob_size[b]  = bytes;
    blob_owner[b] = task;
    memset(blob_data[b], 0, CAP_BLOB_BYTES);

    return install_cap(task, slot, b, CAP_ALL_RIGHTS, -1, -1);
}

int cap_blob_destroy(int task, int handle)
{
    cap_entry *c = resolve_cap(task, handle, NULL);
    int b, t, i;

    if (!c)
        return -CAP_EINVAL;

    b = c->blob;
    if (blob_owner[b] != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob, in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (i = 0; i < CAP_MAX_CAPS; i++)
            if (caps[t][i].used && caps[t][i].blob == b)
                free_cap(t, i);

    blob_used[b]  = 0;
    blob_size[b]  = 0;
    blob_owner[b] = -1;
    memset(blob_data[b], 0, CAP_BLOB_BYTES);

    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_entry *c = resolve_cap(task, handle, NULL);
    if (!c)
        return (unsigned long)-1;
    return blob_size[c->blob];
}

int cap_rights(int task, int handle)
{
    cap_entry *c = resolve_cap(task, handle, NULL);
    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    cap_entry *c = resolve_cap(task, handle, NULL);
    unsigned long size;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    if (len == 0)
        return 0;

    size = blob_size[c->blob];
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, blob_data[c->blob] + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    cap_entry *c = resolve_cap(task, handle, NULL);
    unsigned long size;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    if (len == 0)
        return 0;

    size = blob_size[c->blob];
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(blob_data[c->blob] + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_entry *c;
    int slot, dst;

    c = resolve_cap(task, handle, &slot);
    if (!c)
        return -CAP_EINVAL;
    if (!valid_task(to_task))
        return -CAP_EINVAL;
    if (rights <= 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    dst = find_free_cap_slot(to_task);
    if (dst < 0)
        return -CAP_ENOSPC;

    return install_cap(to_task, dst, c->blob, rights, task, slot);
}

int cap_revoke(int task, int handle)
{
    cap_entry *c;
    int slot, t, i;
    unsigned char dead[CAP_MAX_TASKS][CAP_MAX_CAPS];

    c = resolve_cap(task, handle, &slot);
    if (!c)
        return -CAP_EINVAL;

    /* Snapshot first: the ancestry must be evaluated against the tree as it
     * stands now, before anything is removed. */
    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (i = 0; i < CAP_MAX_CAPS; i++)
            dead[t][i] = 0;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            if (!caps[t][i].used)
                continue;
            if (t == task && i == slot)
                continue; /* the named capability itself survives */
            if (is_descendant(t, i, task, slot))
                dead[t][i] = 1;
        }
    }

    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (i = 0; i < CAP_MAX_CAPS; i++)
            if (dead[t][i])
                free_cap(t, i);

    return 0;
}
