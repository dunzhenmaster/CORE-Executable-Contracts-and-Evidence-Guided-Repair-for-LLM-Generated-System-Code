#include "capability.h"

#include <string.h>

/*
 * Capability-based object manager.
 *
 * All bookkeeping lives in fixed static tables. Handles are unique, never
 * reused tokens; a handle is looked up only in the capability table of the
 * task it was installed in, which makes it task-local and opaque. Capability
 * identity for the derivation tree is a separate, never reused id, so slot
 * reuse cannot resurrect a revoked handle or forge a derivation link.
 */

#define TOTAL_CAPS (CAP_MAX_TASKS * CAP_MAX_CAPS)

typedef struct {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_entry;

typedef struct {
    int used;
    int handle;          /* opaque token returned to the task */
    int blob;
    int rights;
    unsigned long id;    /* unique capability identity, never reused */
    unsigned long parent;/* id of the capability this was derived from, 0 if root */
} cap_entry;

static blob_entry blobs[CAP_MAX_BLOBS];
static cap_entry caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static int task_exists[CAP_MAX_TASKS];

static unsigned long next_handle;
static unsigned long next_id;
static int inited;

static int task_valid(int t)
{
    return t >= 0 && t < CAP_MAX_TASKS && task_exists[t];
}

static cap_entry *find_cap(int task, int handle)
{
    int s;

    if (!task_valid(task))
        return NULL;
    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (caps[task][s].used && caps[task][s].handle == handle)
            return &caps[task][s];
    }
    return NULL;
}

static cap_entry *find_cap_by_id(unsigned long id)
{
    int t, s;

    if (id == 0)
        return NULL;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].used && caps[t][s].id == id)
                return &caps[t][s];
        }
    }
    return NULL;
}

static cap_entry *alloc_cap_slot(int task)
{
    int s;

    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!caps[task][s].used)
            return &caps[task][s];
    }
    return NULL;
}

int cap_init(void)
{
    memset(blobs, 0, sizeof(blobs));
    memset(caps, 0, sizeof(caps));
    memset(task_exists, 0, sizeof(task_exists));
    next_handle = 0;
    next_id = 1;
    inited = 1;
    return 0;
}

int cap_task_create(void)
{
    int t;

    if (!inited && cap_init() != 0)
        return -1;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_exists[t]) {
            task_exists[t] = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b;
    cap_entry *slot;

    if (!task_valid(task))
        return -1;
    if (bytes == 0 || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!blobs[b].used)
            break;
    }
    if (b == CAP_MAX_BLOBS)
        return -1;

    slot = alloc_cap_slot(task);
    if (slot == NULL)
        return -1;

    memset(&blobs[b], 0, sizeof(blobs[b]));
    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;

    slot->used = 1;
    slot->handle = (int)next_handle;
    next_handle++;
    slot->blob = b;
    slot->rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    slot->id = next_id;
    next_id++;
    slot->parent = 0;

    return slot->handle;
}

int cap_blob_destroy(int task, int handle)
{
    cap_entry *c;
    blob_entry *b;
    int t, s;

    c = find_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;

    b = &blobs[c->blob];
    if (!b->used)
        return -CAP_EINVAL;
    if (b->owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob, in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].used && caps[t][s].blob == c->blob)
                memset(&caps[t][s], 0, sizeof(caps[t][s]));
        }
    }
    memset(b, 0, sizeof(*b));
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_entry *c;

    c = find_cap(task, handle);
    if (c == NULL)
        return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_entry *c;

    c = find_cap(task, handle);
    if (c == NULL)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    cap_entry *c;
    blob_entry *b;

    c = find_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    b = &blobs[c->blob];
    if (!b->used)
        return -CAP_EINVAL;
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, b->data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    cap_entry *c;
    blob_entry *b;

    c = find_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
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

    memcpy(b->data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_entry *c;
    cap_entry *slot;
    const int all_rights = CAP_READ | CAP_WRITE | CAP_GRANT;

    c = find_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;
    if (!task_valid(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~all_rights) != 0)
        return -CAP_EINVAL;

    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    slot = alloc_cap_slot(to_task);
    if (slot == NULL)
        return -CAP_ENOSPC;

    slot->used = 1;
    slot->handle = (int)next_handle;
    next_handle++;
    slot->blob = c->blob;
    slot->rights = rights;
    slot->id = next_id;
    next_id++;
    slot->parent = c->id;

    return slot->handle;
}

int cap_revoke(int task, int handle)
{
    cap_entry *target;
    unsigned long doomed[TOTAL_CAPS];
    int ndoom = 0;
    int t, s, k, steps;

    target = find_cap(task, handle);
    if (target == NULL)
        return -CAP_EINVAL;

    /*
     * First collect every live capability whose derivation chain reaches the
     * target, so that clearing entries mid-walk cannot truncate a chain.
     */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            unsigned long p;
            int desc = 0;

            if (!caps[t][s].used || caps[t][s].id == target->id)
                continue;

            p = caps[t][s].parent;
            for (steps = 0; steps < TOTAL_CAPS && p != 0; steps++) {
                cap_entry *pc;

                if (p == target->id) {
                    desc = 1;
                    break;
                }
                pc = find_cap_by_id(p);
                if (pc == NULL)
                    break;
                p = pc->parent;
            }
            if (desc && ndoom < TOTAL_CAPS)
                doomed[ndoom++] = caps[t][s].id;
        }
    }

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (!caps[t][s].used)
                continue;
            for (k = 0; k < ndoom; k++) {
                if (caps[t][s].id == doomed[k]) {
                    memset(&caps[t][s], 0, sizeof(caps[t][s]));
                    break;
                }
            }
        }
    }

    return 0;
}
