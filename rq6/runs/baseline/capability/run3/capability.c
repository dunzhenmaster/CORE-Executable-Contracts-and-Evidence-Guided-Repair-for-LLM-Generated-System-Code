#include "capability.h"

#include <string.h>

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define CAP_SLOTS      (CAP_MAX_TASKS * CAP_MAX_CAPS)

/* One installed capability. A handle is the slot's opaque serial token, so a
 * retired handle (revoked, invalidated, or belonging to another task) never
 * becomes usable again just because a slot is reused. */
typedef struct {
    int used;
    int task;      /* task that owns this slot */
    int blob;      /* blob index designated by this capability */
    int rights;    /* CAP_* bitmask */
    int parent;    /* serial of the capability this was derived from, -1 for a root */
    int serial;    /* opaque handle token, unique among live capabilities */
} cap_slot;

static int task_used[CAP_MAX_TASKS];

static int blob_used[CAP_MAX_BLOBS];
static unsigned long blob_bytes[CAP_MAX_BLOBS];
static int blob_owner[CAP_MAX_BLOBS];
static unsigned char blob_data[CAP_MAX_BLOBS][CAP_BLOB_BYTES];

static cap_slot caps[CAP_SLOTS];
static int next_serial;

static int valid_task(int task) {
    return task >= 0 && task < CAP_MAX_TASKS && task_used[task];
}

static cap_slot *find_cap(int task, int handle) {
    int i;
    if (handle < 0 || !valid_task(task))
        return NULL;
    for (i = 0; i < CAP_SLOTS; i++) {
        cap_slot *c = &caps[i];
        if (c->used && c->task == task && c->serial == handle)
            return c;
    }
    return NULL;
}

static cap_slot *find_serial(int serial) {
    int i;
    if (serial < 0)
        return NULL;
    for (i = 0; i < CAP_SLOTS; i++) {
        if (caps[i].used && caps[i].serial == serial)
            return &caps[i];
    }
    return NULL;
}

static cap_slot *free_slot_for(int task) {
    int s;
    for (s = 0; s < CAP_MAX_CAPS; s++) {
        cap_slot *c = &caps[task * CAP_MAX_CAPS + s];
        if (!c->used)
            return c;
    }
    return NULL;
}

static int alloc_serial(void) {
    for (;;) {
        next_serial++;
        next_serial &= 0x7FFFFFFF;
        if (next_serial == 0)
            continue;
        if (find_serial(next_serial) == NULL)
            return next_serial;
    }
}

int cap_init(void) {
    memset(task_used, 0, sizeof(task_used));
    memset(blob_used, 0, sizeof(blob_used));
    memset(blob_bytes, 0, sizeof(blob_bytes));
    memset(blob_owner, 0, sizeof(blob_owner));
    memset(blob_data, 0, sizeof(blob_data));
    memset(caps, 0, sizeof(caps));
    next_serial = 0;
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
    int b;
    cap_slot *c;

    if (!valid_task(task))
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!blob_used[b])
            break;
    }
    if (b == CAP_MAX_BLOBS)
        return -1;

    c = free_slot_for(task);
    if (c == NULL)
        return -1;

    blob_used[b] = 1;
    blob_bytes[b] = bytes;
    blob_owner[b] = task;

    c->used = 1;
    c->task = task;
    c->blob = b;
    c->rights = CAP_ALL_RIGHTS;
    c->parent = -1;
    c->serial = alloc_serial();
    return c->serial;
}

int cap_blob_destroy(int task, int handle) {
    cap_slot *c = find_cap(task, handle);
    int b;
    int i;

    if (c == NULL)
        return -CAP_EINVAL;
    b = c->blob;
    if (!blob_used[b] || blob_owner[b] != task)
        return -CAP_EPERM;

    for (i = 0; i < CAP_SLOTS; i++) {
        if (caps[i].used && caps[i].blob == b)
            caps[i].used = 0;
    }
    blob_used[b] = 0;
    blob_bytes[b] = 0;
    blob_owner[b] = -1;
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    cap_slot *c = find_cap(task, handle);
    if (c == NULL)
        return (unsigned long)-1;
    return blob_bytes[c->blob];
}

int cap_rights(int task, int handle) {
    cap_slot *c = find_cap(task, handle);
    if (c == NULL)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len) {
    cap_slot *c = find_cap(task, handle);
    unsigned long size;

    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    size = blob_bytes[c->blob];
    if (off > size)
        return -CAP_EFAULT;
    if (len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;
    memcpy(dst, &blob_data[c->blob][off], (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len) {
    cap_slot *c = find_cap(task, handle);
    unsigned long size;

    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    size = blob_bytes[c->blob];
    if (off > size)
        return -CAP_EFAULT;
    if (len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;
    memcpy(&blob_data[c->blob][off], src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights) {
    cap_slot *c = find_cap(task, handle);
    cap_slot *dest;

    if (c == NULL)
        return -CAP_EINVAL;
    if (!valid_task(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    dest = free_slot_for(to_task);
    if (dest == NULL)
        return -CAP_ENOSPC;

    dest->used = 1;
    dest->task = to_task;
    dest->blob = c->blob;
    dest->rights = rights;
    dest->parent = c->serial;
    dest->serial = alloc_serial();
    return dest->serial;
}

int cap_revoke(int task, int handle) {
    cap_slot *c = find_cap(task, handle);
    int mark[CAP_SLOTS];
    int target;
    int i;

    if (c == NULL)
        return -CAP_EINVAL;
    target = c->serial;

    memset(mark, 0, sizeof(mark));
    for (i = 0; i < CAP_SLOTS; i++) {
        int p;
        if (!caps[i].used || caps[i].serial == target)
            continue;
        p = caps[i].parent;
        while (p != -1) {
            cap_slot *par;
            if (p == target) {
                mark[i] = 1;
                break;
            }
            par = find_serial(p);
            if (par == NULL)
                break;
            p = par->parent;
        }
    }
    for (i = 0; i < CAP_SLOTS; i++) {
        if (mark[i])
            caps[i].used = 0;
    }
    return 0;
}
