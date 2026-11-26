#include "capability.h"

#include <limits.h>

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

typedef struct {
    int used;
    int serial;
    int blob;
    int rights;
    int parent; /* serial of the capability this one was derived from, 0 for roots */
} cap_slot;

typedef struct {
    int alive;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_slot;

static int task_used[CAP_MAX_TASKS];
static cap_slot caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static blob_slot blobs[CAP_MAX_BLOBS];
static int next_serial;

int cap_init(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        task_used[t] = 0;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            caps[t][s].used = 0;
            caps[t][s].serial = 0;
            caps[t][s].blob = -1;
            caps[t][s].rights = 0;
            caps[t][s].parent = 0;
        }
    }
    for (int b = 0; b < CAP_MAX_BLOBS; b++) {
        blobs[b].alive = 0;
        blobs[b].owner = -1;
        blobs[b].size = 0;
    }
    next_serial = 1;
    return 0;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_used[t]) {
            task_used[t] = 1;
            for (int s = 0; s < CAP_MAX_CAPS; s++)
                caps[t][s].used = 0;
            return t;
        }
    }
    return -1;
}

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && task_used[task];
}

/* A handle is the serial of a live capability in the caller's own table.
 * Serials are never reused, so revoked/invalidated handles stay dead. */
static cap_slot *lookup(int task, int handle)
{
    if (!task_valid(task) || handle <= 0)
        return 0;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        cap_slot *c = &caps[task][s];
        if (c->used && c->serial == handle) {
            if (c->blob < 0 || !blobs[c->blob].alive)
                return 0;
            return c;
        }
    }
    return 0;
}

static int alloc_serial(void)
{
    if (next_serial >= INT_MAX)
        return -1;
    return next_serial++;
}

static cap_slot *install(int task, int blob, int rights, int parent)
{
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        cap_slot *c = &caps[task][s];
        if (!c->used) {
            int serial = alloc_serial();
            if (serial < 0)
                return 0;
            c->used = 1;
            c->serial = serial;
            c->blob = blob;
            c->rights = rights;
            c->parent = parent;
            return c;
        }
    }
    return 0;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (!task_valid(task) || bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;
    int b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].alive) {
            b = i;
            break;
        }
    }
    if (b < 0)
        return -1;
    cap_slot *c = install(task, b, CAP_ALL_RIGHTS, 0);
    if (!c)
        return -1;
    blobs[b].alive = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    return c->serial;
}

int cap_blob_destroy(int task, int handle)
{
    cap_slot *c = lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;
    int b = c->blob;
    if (blobs[b].owner != task)
        return -CAP_EPERM;
    blobs[b].alive = 0;
    blobs[b].owner = -1;
    blobs[b].size = 0;
    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int s = 0; s < CAP_MAX_CAPS; s++)
            if (caps[t][s].used && caps[t][s].blob == b)
                caps[t][s].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_slot *c = lookup(task, handle);
    if (!c)
        return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_slot *c = lookup(task, handle);
    if (!c)
        return -1;
    return c->rights;
}

static long access(int task, int handle, unsigned long off, void *buf,
                   unsigned long len, int right, int write)
{
    cap_slot *c = lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & right))
        return -CAP_EPERM;
    unsigned long size = blobs[c->blob].size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!buf)
        return -CAP_EFAULT;
    unsigned char *data = blobs[c->blob].data;
    unsigned char *u = (unsigned char *)buf;
    for (unsigned long i = 0; i < len; i++) {
        if (write)
            data[off + i] = u[i];
        else
            u[i] = data[off + i];
    }
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    return access(task, handle, off, dst, len, CAP_READ, 0);
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    return access(task, handle, off, (void *)src, len, CAP_WRITE, 1);
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_slot *c = lookup(task, handle);
    if (!c || !task_valid(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;
    cap_slot *n = install(to_task, c->blob, rights, c->serial);
    if (!n)
        return -CAP_ENOSPC;
    return n->serial;
}

int cap_revoke(int task, int handle)
{
    cap_slot *c = lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;

    /* Every live derived capability's parent is itself live, so a fixed-point
     * sweep over parent serials reaches exactly the transitive descendants. */
    int doomed[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int n = 0;
    doomed[n++] = c->serial;
    int changed = 1;
    while (changed) {
        changed = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            for (int s = 0; s < CAP_MAX_CAPS; s++) {
                cap_slot *d = &caps[t][s];
                if (!d->used || d->serial == c->serial)
                    continue;
                int marked = 0;
                for (int i = 0; i < n; i++)
                    if (d->parent == doomed[i]) {
                        marked = 1;
                        break;
                    }
                if (marked) {
                    int already = 0;
                    for (int i = 0; i < n; i++)
                        if (d->serial == doomed[i]) {
                            already = 1;
                            break;
                        }
                    if (!already) {
                        doomed[n++] = d->serial;
                        changed = 1;
                    }
                }
            }
        }
    }
    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            cap_slot *d = &caps[t][s];
            if (!d->used || d->serial == c->serial)
                continue;
            for (int i = 0; i < n; i++)
                if (d->serial == doomed[i]) {
                    d->used = 0;
                    break;
                }
        }
    return 0;
}