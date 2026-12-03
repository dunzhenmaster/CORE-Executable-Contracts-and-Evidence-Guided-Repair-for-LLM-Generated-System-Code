/*
 * Capability-based object manager.
 *
 * Design notes
 * ------------
 * All state lives in fixed tables declared in this translation unit.
 *
 * Handles are opaque tokens: each installed capability is stamped with a
 * globally unique, strictly increasing serial number, and the handle value IS
 * that serial.  A handle is therefore valid only for the task whose table holds
 * the matching entry, and a freed slot that is later reused gets a brand new
 * serial, so stale handle values can never match again (permanent invalidation,
 * even across blob-slot and capability-slot reuse).
 *
 * Derivation is tracked with a parent pointer (the serial of the capability the
 * entry was granted from); revocation walks that parent relation transitively.
 * Parent pointers can never dangle in a harmful way because serials are never
 * reused within a run.
 */

#include "capability.h"

#include <string.h>

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

struct cap_entry {
    int used;
    int blob;    /* index into blobs[] */
    int rights;  /* CAP_* bitmask */
    int parent;  /* serial of the capability this one was derived from, 0 = root */
    int serial;  /* this capability's handle value */
};

struct blob_entry {
    int used;
    int owner;   /* task id of the creating task */
    unsigned long size;
    unsigned char bytes[CAP_BLOB_BYTES];
};

static struct cap_entry caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static struct blob_entry blobs[CAP_MAX_BLOBS];
static int task_used[CAP_MAX_TASKS];
static int next_serial = 1; /* 0 is reserved as "no parent" */

/* ----------------------------------------------------------------------- */
/* helpers                                                                 */

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && task_used[task];
}

static struct cap_entry *find_cap(int task, int handle)
{
    int i;

    if (handle <= 0)
        return NULL;
    if (!task_valid(task))
        return NULL;
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (caps[task][i].used && caps[task][i].serial == handle)
            return &caps[task][i];
    }
    return NULL;
}

static int free_cap_slot(int task)
{
    int i;

    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (!caps[task][i].used)
            return i;
    }
    return -1;
}

static int free_blob_slot(void)
{
    int i;

    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].used)
            return i;
    }
    return -1;
}

/* ----------------------------------------------------------------------- */
/* lifecycle                                                               */

int cap_init(void)
{
    int t, i;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        task_used[t] = 0;
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            caps[t][i].used = 0;
            caps[t][i].blob = -1;
            caps[t][i].rights = 0;
            caps[t][i].parent = 0;
            caps[t][i].serial = 0;
        }
    }
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        blobs[i].used = 0;
        blobs[i].owner = -1;
        blobs[i].size = 0;
        memset(blobs[i].bytes, 0, CAP_BLOB_BYTES);
    }
    next_serial = 1;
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

/* ----------------------------------------------------------------------- */
/* blobs                                                                   */

int cap_blob_create(int task, unsigned long bytes)
{
    struct blob_entry *bl;
    struct cap_entry *c;
    int b, i;

    if (!task_valid(task))
        return -1;
    if (bytes == 0 || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    b = free_blob_slot();
    if (b < 0)
        return -1;
    i = free_cap_slot(task);
    if (i < 0)
        return -1; /* no partial state: nothing committed yet */

    bl = &blobs[b];
    bl->used = 1;
    bl->owner = task;
    bl->size = bytes;
    memset(bl->bytes, 0, CAP_BLOB_BYTES);

    c = &caps[task][i];
    c->used = 1;
    c->blob = b;
    c->rights = CAP_ALL_RIGHTS;
    c->parent = 0;
    c->serial = next_serial++;

    return c->serial;
}

int cap_blob_destroy(int task, int handle)
{
    struct cap_entry *c;
    int b, t, i;

    c = find_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;

    b = c->blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !blobs[b].used)
        return -CAP_EINVAL;
    if (blobs[b].owner != task)
        return -CAP_EPERM;

    blobs[b].used = 0;
    blobs[b].owner = -1;
    blobs[b].size = 0;

    /* Every capability on this blob, in every task, becomes permanently dead. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            if (caps[t][i].used && caps[t][i].blob == b)
                caps[t][i].used = 0;
        }
    }
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct cap_entry *c = find_cap(task, handle);

    if (c == NULL)
        return (unsigned long)-1;
    if (c->blob < 0 || !blobs[c->blob].used)
        return (unsigned long)-1;
    return blobs[c->blob].size;
}

/* ----------------------------------------------------------------------- */
/* access                                                                  */

int cap_rights(int task, int handle)
{
    struct cap_entry *c = find_cap(task, handle);

    if (c == NULL)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    struct cap_entry *c;
    struct blob_entry *b;

    c = find_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;
    if ((c->rights & CAP_READ) == 0)
        return -CAP_EPERM;

    b = &blobs[c->blob];
    if (!b->used)
        return -CAP_EINVAL;

    /* Range first: off <= size and off + len <= size (overflow-safe form). */
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, b->bytes + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    struct cap_entry *c;
    struct blob_entry *b;

    c = find_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;
    if ((c->rights & CAP_WRITE) == 0)
        return -CAP_EPERM;

    b = &blobs[c->blob];
    if (!b->used)
        return -CAP_EINVAL;

    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(b->bytes + off, src, (size_t)len);
    return (long)len;
}

/* ----------------------------------------------------------------------- */
/* grant / revoke                                                          */

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct cap_entry *c, *nc;
    int i;

    c = find_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;
    if (!task_valid(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;

    /* Refusals of authority. */
    if ((c->rights & CAP_GRANT) == 0)
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    i = free_cap_slot(to_task);
    if (i < 0)
        return -CAP_ENOSPC;

    nc = &caps[to_task][i];
    nc->used = 1;
    nc->blob = c->blob;
    nc->rights = rights;
    nc->parent = c->serial;
    nc->serial = next_serial++;

    return nc->serial;
}

int cap_revoke(int task, int handle)
{
    struct cap_entry *c;
    int stack[CAP_MAX_TASKS * CAP_MAX_CAPS + 2];
    int sp = 0, t, i;

    c = find_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;

    /* Walk the derivation tree below `c`; `c` itself survives. */
    stack[sp++] = c->serial;
    while (sp > 0) {
        int parent = stack[--sp];

        for (t = 0; t < CAP_MAX_TASKS; t++) {
            for (i = 0; i < CAP_MAX_CAPS; i++) {
                struct cap_entry *d = &caps[t][i];

                if (d->used && d->parent == parent) {
                    stack[sp++] = d->serial;
                    d->used = 0;
                }
            }
        }
    }
    return 0;
}
