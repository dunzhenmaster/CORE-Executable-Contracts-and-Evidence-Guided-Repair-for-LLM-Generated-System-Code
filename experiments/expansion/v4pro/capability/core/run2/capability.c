#include "capability.h"

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

struct blob {
    int used;
    int owner;              /* task id that created the blob */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

struct cap {
    int used;
    int handle;             /* opaque token, never reused */
    int blob;               /* index of the designated blob */
    int rights;             /* rights bitmask */
    int parent;             /* handle this cap was derived from, -1 if creator */
};

static struct blob blobs[CAP_MAX_BLOBS];
static struct cap caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static int task_used[CAP_MAX_TASKS];
static int next_handle;     /* monotonic; never decremented outside cap_init */

int cap_init(void) {
    int t, s;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        task_used[t] = 0;
        for (s = 0; s < CAP_MAX_CAPS; s++)
            caps[t][s].used = 0;
    }
    for (s = 0; s < CAP_MAX_BLOBS; s++)
        blobs[s].used = 0;
    next_handle = 0;
    return 0;
}

static struct cap *find_cap(int task, int handle) {
    int s;

    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task])
        return (struct cap *)0;
    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (caps[task][s].used && caps[task][s].handle == handle)
            return &caps[task][s];
    return (struct cap *)0;
}

int cap_task_create(void) {
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++)
        if (!task_used[t]) {
            task_used[t] = 1;
            return t;
        }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes) {
    int b, s, bslot = -1, cslot = -1, h;

    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task])
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;
    for (b = 0; b < CAP_MAX_BLOBS; b++)
        if (!blobs[b].used) {
            bslot = b;
            break;
        }
    if (bslot < 0)
        return -1;
    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (!caps[task][s].used) {
            cslot = s;
            break;
        }
    if (cslot < 0)
        return -1; /* no partial state: nothing written yet */

    h = next_handle++;
    for (b = 0; b < CAP_BLOB_BYTES; b++)
        blobs[bslot].data[b] = 0;
    blobs[bslot].used = 1;
    blobs[bslot].owner = task;
    blobs[bslot].size = bytes;

    caps[task][cslot].used = 1;
    caps[task][cslot].handle = h;
    caps[task][cslot].blob = bslot;
    caps[task][cslot].rights = ALL_RIGHTS;
    caps[task][cslot].parent = -1;
    return h;
}

int cap_blob_destroy(int task, int handle) {
    struct cap *c = find_cap(task, handle);
    int t, s, b;

    if (!c)
        return -CAP_EINVAL;
    if (blobs[c->blob].owner != task)
        return -CAP_EPERM;

    b = c->blob;
    /* every capability on this blob, in every task, dies permanently */
    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (s = 0; s < CAP_MAX_CAPS; s++)
            if (caps[t][s].used && caps[t][s].blob == b)
                caps[t][s].used = 0;
    blobs[b].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    struct cap *c = find_cap(task, handle);

    if (!c)
        return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle) {
    struct cap *c = find_cap(task, handle);

    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len) {
    struct cap *c = find_cap(task, handle);
    unsigned long size, i;
    const unsigned char *srcp;
    unsigned char *dstp;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    size = blobs[c->blob].size;
    if (off > size)
        return -CAP_EFAULT;
    if (len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0; /* no-op; pointer not examined */
    if (dst == NULL)
        return -CAP_EFAULT;

    srcp = blobs[c->blob].data + off;
    dstp = (unsigned char *)dst;
    for (i = 0; i < len; i++)
        dstp[i] = srcp[i];
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len) {
    struct cap *c = find_cap(task, handle);
    unsigned long size, i;
    const unsigned char *srcp;
    unsigned char *dstp;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    size = blobs[c->blob].size;
    if (off > size)
        return -CAP_EFAULT;
    if (len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0; /* no-op; pointer not examined */
    if (src == NULL)
        return -CAP_EFAULT;

    srcp = (const unsigned char *)src;
    dstp = blobs[c->blob].data + off;
    for (i = 0; i < len; i++)
        dstp[i] = srcp[i];
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights) {
    struct cap *c = find_cap(task, handle);
    int s, cslot = -1, h;

    if (!c)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !task_used[to_task])
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM; /* may not confer rights the caller lacks */
    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (!caps[to_task][s].used) {
            cslot = s;
            break;
        }
    if (cslot < 0)
        return -CAP_ENOSPC; /* no partial state */

    h = next_handle++;
    caps[to_task][cslot].used = 1;
    caps[to_task][cslot].handle = h;
    caps[to_task][cslot].blob = c->blob;
    caps[to_task][cslot].rights = rights;
    caps[to_task][cslot].parent = handle;
    return h;
}

static int handle_in(const int *list, int n, int h) {
    int i;

    for (i = 0; i < n; i++)
        if (list[i] == h)
            return 1;
    return 0;
}

int cap_revoke(int task, int handle) {
    struct cap *c = find_cap(task, handle);
    int killed[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int n, changed, t, s;

    if (!c)
        return -CAP_EINVAL;

    /* fixpoint over handles: seed with the target, then collect every cap
     * whose derivation ancestor (direct or transitive) is in the set. */
    killed[0] = handle;
    n = 1;
    do {
        changed = 0;
        for (t = 0; t < CAP_MAX_TASKS; t++)
            for (s = 0; s < CAP_MAX_CAPS; s++) {
                struct cap *d = &caps[t][s];
                if (!d->used)
                    continue;
                if (d->handle == handle)
                    continue; /* the revoked capability itself survives */
                if (handle_in(killed, n, d->handle))
                    continue;
                if (handle_in(killed, n, d->parent)) {
                    killed[n++] = d->handle;
                    changed = 1;
                }
            }
    } while (changed);

    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (s = 0; s < CAP_MAX_CAPS; s++)
            if (caps[t][s].used &&
                caps[t][s].handle != handle &&
                handle_in(killed, n, caps[t][s].handle))
                caps[t][s].used = 0;
    return 0;
}
