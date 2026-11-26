#include <string.h>

#include "capability.h"

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

typedef struct {
    int used;
    int handle;
    int blob;    /* index into blobs[] */
    int rights;
    int parent;  /* handle of the capability this one was derived from, or -1 */
} cap_slot;

typedef struct {
    int used;
    int owner;                /* task index */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_slot;

static int task_used[CAP_MAX_TASKS];
static cap_slot caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static blob_slot blobs[CAP_MAX_BLOBS];

/*
 * Handles are opaque tokens that are globally unique and never reused, so a
 * stale handle can never name a later capability or a reused table slot.
 */
static unsigned long next_handle = 1;

static int alloc_handle(void) {
    unsigned long v = next_handle++ & 0x7fffffffUL;
    if (v == 0)
        v = next_handle++ & 0x7fffffffUL;
    return (int)v;
}

static int task_valid(int task) {
    return task >= 0 && task < CAP_MAX_TASKS && task_used[task];
}

/* Find the capability named by `handle` in `task`'s own table. */
static cap_slot *find_cap(int task, int handle, int *slot_out) {
    int i;

    if (!task_valid(task) || handle < 0)
        return NULL;
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (caps[task][i].used && caps[task][i].handle == handle) {
            if (slot_out)
                *slot_out = i;
            return &caps[task][i];
        }
    }
    return NULL;
}

static void free_cap(int task, int slot) {
    memset(&caps[task][slot], 0, sizeof caps[task][slot]);
}

/* Invalidate every capability derived from `parent_handle`, in every task. */
static void revoke_descendants(int parent_handle) {
    int t, s;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].used && caps[t][s].parent == parent_handle) {
                int h = caps[t][s].handle;
                free_cap(t, s);
                revoke_descendants(h);
            }
        }
    }
}

int cap_init(void) {
    int t, b;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        int s;
        task_used[t] = 0;
        for (s = 0; s < CAP_MAX_CAPS; s++)
            free_cap(t, s);
    }
    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        memset(&blobs[b], 0, sizeof blobs[b]);
    }
    return 0;
}

int cap_task_create(void) {
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_used[t]) {
            task_used[t] = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes) {
    int b, s;

    if (!task_valid(task))
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++)
        if (!blobs[b].used)
            break;
    if (b == CAP_MAX_BLOBS)
        return -1;

    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (!caps[task][s].used)
            break;
    if (s == CAP_MAX_CAPS)
        return -1;

    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    memset(blobs[b].data, 0, sizeof blobs[b].data);

    caps[task][s].used = 1;
    caps[task][s].handle = alloc_handle();
    caps[task][s].blob = b;
    caps[task][s].rights = ALL_RIGHTS;
    caps[task][s].parent = -1;

    return caps[task][s].handle;
}

int cap_blob_destroy(int task, int handle) {
    cap_slot *c;
    int blob, t, s;

    c = find_cap(task, handle, NULL);
    if (!c)
        return -CAP_EINVAL;

    blob = c->blob;
    if (blob < 0 || blob >= CAP_MAX_BLOBS || !blobs[blob].used)
        return -CAP_EINVAL;

    if (blobs[blob].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].used && caps[t][s].blob == blob)
                free_cap(t, s);
        }
    }
    memset(&blobs[blob], 0, sizeof blobs[blob]);
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    cap_slot *c = find_cap(task, handle, NULL);

    if (!c)
        return (unsigned long)-1;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS || !blobs[c->blob].used)
        return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle) {
    cap_slot *c = find_cap(task, handle, NULL);

    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len) {
    cap_slot *c = find_cap(task, handle, NULL);
    blob_slot *b;
    unsigned long size;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS || !blobs[c->blob].used)
        return -CAP_EINVAL;

    b = &blobs[c->blob];
    size = b->size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!dst)
        return -CAP_EFAULT;

    memcpy(dst, b->data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len) {
    cap_slot *c = find_cap(task, handle, NULL);
    blob_slot *b;
    unsigned long size;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS || !blobs[c->blob].used)
        return -CAP_EINVAL;

    b = &blobs[c->blob];
    size = b->size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!src)
        return -CAP_EFAULT;

    memcpy(b->data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights) {
    cap_slot *c;
    int s;

    c = find_cap(task, handle, NULL);
    if (!c)
        return -CAP_EINVAL;

    /* An empty request or one naming undefined bits is a bad argument. */
    if (rights == 0 || (rights & ~ALL_RIGHTS) != 0)
        return -CAP_EINVAL;

    if (!task_valid(to_task))
        return -CAP_EINVAL;

    /* Refusals of authority: no CAP_GRANT, or rights the caller lacks. */
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (!caps[to_task][s].used)
            break;
    if (s == CAP_MAX_CAPS)
        return -CAP_ENOSPC;

    caps[to_task][s].used = 1;
    caps[to_task][s].handle = alloc_handle();
    caps[to_task][s].blob = c->blob;
    caps[to_task][s].rights = rights;
    caps[to_task][s].parent = c->handle;

    return caps[to_task][s].handle;
}

int cap_revoke(int task, int handle) {
    cap_slot *c = find_cap(task, handle, NULL);

    if (!c)
        return -CAP_EINVAL;
    revoke_descendants(c->handle);
    return 0;
}
