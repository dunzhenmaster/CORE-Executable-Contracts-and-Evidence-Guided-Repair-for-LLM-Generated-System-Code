#include "capability.h"

#include <string.h>

/* ---- internal tables ---- */

typedef struct {
    int handle;   /* 0 means empty slot */
    int blob;     /* index into blob table */
    int rights;   /* CAP_* bitmask */
    int parent;   /* handle of the capability this one was derived from, 0 if root */
} cap_slot;

typedef struct {
    int used;
    cap_slot caps[CAP_MAX_CAPS];
} task_entry;

typedef struct {
    int used;
    int owner;                /* task id of owner, -1 if unused */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_entry;

static task_entry tasks[CAP_MAX_TASKS];
static blob_entry blobs[CAP_MAX_BLOBS];
static int next_handle; /* monotonically increasing; handles are never reused */

/* ---- helpers ---- */

static int valid_task(int task) {
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task].used;
}

/* find the slot in `task` holding exactly `handle`, or -1 */
static int find_slot(int task, int handle) {
    int i;
    if (!valid_task(task) || handle == 0)
        return -1;
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (tasks[task].caps[i].handle == handle)
            return i;
    }
    return -1;
}

/* find a live capability by its global (unique) handle, any task */
static cap_slot *find_cap_any(int handle) {
    int t, i;
    if (handle == 0)
        return NULL;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            if (tasks[t].caps[i].handle == handle)
                return &tasks[t].caps[i];
        }
    }
    return NULL;
}

/* true if `handle` is equal to or transitively derived from `ancestor` */
static int derived_from(int handle, int ancestor) {
    int guard = CAP_MAX_TASKS * CAP_MAX_CAPS + 2;
    if (handle == ancestor)
        return 1;
    while (handle != 0 && guard-- > 0) {
        cap_slot *c = find_cap_any(handle);
        if (c == NULL)
            return 0;
        if (c->parent == ancestor)
            return 1;
        if (c->parent == 0)
            return 0;
        handle = c->parent;
    }
    return 0;
}

static void clear_slot(cap_slot *c) {
    c->handle = 0;
    c->blob = -1;
    c->rights = 0;
    c->parent = 0;
}

/* ---- API ---- */

int cap_init(void) {
    int t, i, b;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        tasks[t].used = 0;
        for (i = 0; i < CAP_MAX_CAPS; i++)
            clear_slot(&tasks[t].caps[i]);
    }
    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        blobs[b].used = 0;
        blobs[b].owner = -1;
        blobs[b].size = 0;
        memset(blobs[b].data, 0, sizeof(blobs[b].data));
    }
    next_handle = 0;
    return 0;
}

int cap_task_create(void) {
    int t;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used) {
            int i;
            tasks[t].used = 1;
            for (i = 0; i < CAP_MAX_CAPS; i++)
                clear_slot(&tasks[t].caps[i]);
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes) {
    int b, slot = -1, i;
    blob_entry *be;
    cap_slot *cs;

    if (!valid_task(task))
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!blobs[b].used) {
            slot = b;
            break;
        }
    }
    if (slot < 0)
        return -1;

    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (tasks[task].caps[i].handle == 0)
            break;
    }
    if (i == CAP_MAX_CAPS)
        return -1;

    be = &blobs[slot];
    be->used = 1;
    be->owner = task;
    be->size = bytes;
    memset(be->data, 0, sizeof(be->data));

    cs = &tasks[task].caps[i];
    cs->handle = ++next_handle;
    cs->blob = slot;
    cs->rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    cs->parent = 0;

    return cs->handle;
}

int cap_blob_destroy(int task, int handle) {
    int idx = find_slot(task, handle);
    int blob, t, i;

    if (idx < 0)
        return -CAP_EINVAL;
    blob = tasks[task].caps[idx].blob;
    if (blob < 0 || blob >= CAP_MAX_BLOBS || !blobs[blob].used)
        return -CAP_EINVAL;
    if (blobs[blob].owner != task)
        return -CAP_EPERM;

    blobs[blob].used = 0;
    blobs[blob].owner = -1;
    blobs[blob].size = 0;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            if (tasks[t].caps[i].handle != 0 && tasks[t].caps[i].blob == blob)
                clear_slot(&tasks[t].caps[i]);
        }
    }
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    int idx = find_slot(task, handle);
    int blob;

    if (idx < 0)
        return (unsigned long)-1;
    blob = tasks[task].caps[idx].blob;
    if (blob < 0 || blob >= CAP_MAX_BLOBS || !blobs[blob].used)
        return (unsigned long)-1;
    return blobs[blob].size;
}

int cap_rights(int task, int handle) {
    int idx = find_slot(task, handle);
    if (idx < 0)
        return -1;
    return tasks[task].caps[idx].rights;
}

/* shared range validation: returns 0 if the range is legal, -CAP_EFAULT otherwise */
static int check_range(unsigned long size, unsigned long off, unsigned long len) {
    if (off > size)
        return -CAP_EFAULT;
    if (len > size - off)
        return -CAP_EFAULT;
    return 0;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len) {
    int idx = find_slot(task, handle);
    int blob, rc;

    if (idx < 0)
        return -CAP_EINVAL;
    if (!(tasks[task].caps[idx].rights & CAP_READ))
        return -CAP_EPERM;

    blob = tasks[task].caps[idx].blob;
    if (blob < 0 || blob >= CAP_MAX_BLOBS || !blobs[blob].used)
        return -CAP_EINVAL;

    rc = check_range(blobs[blob].size, off, len);
    if (rc != 0)
        return rc;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, blobs[blob].data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len) {
    int idx = find_slot(task, handle);
    int blob, rc;

    if (idx < 0)
        return -CAP_EINVAL;
    if (!(tasks[task].caps[idx].rights & CAP_WRITE))
        return -CAP_EPERM;

    blob = tasks[task].caps[idx].blob;
    if (blob < 0 || blob >= CAP_MAX_BLOBS || !blobs[blob].used)
        return -CAP_EINVAL;

    rc = check_range(blobs[blob].size, off, len);
    if (rc != 0)
        return rc;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(blobs[blob].data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights) {
    int idx, slot = -1, i;
    cap_slot *caller;

    if (!valid_task(task))
        return -CAP_EINVAL;
    idx = find_slot(task, handle);
    if (idx < 0)
        return -CAP_EINVAL;
    if (!valid_task(to_task))
        return -CAP_EINVAL;
    if (rights <= 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;

    caller = &tasks[task].caps[idx];
    if (!(caller->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~caller->rights) != 0)
        return -CAP_EPERM;

    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (tasks[to_task].caps[i].handle == 0) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -CAP_ENOSPC;

    tasks[to_task].caps[slot].handle = ++next_handle;
    tasks[to_task].caps[slot].blob = caller->blob;
    tasks[to_task].caps[slot].rights = rights;
    tasks[to_task].caps[slot].parent = caller->handle;

    return tasks[to_task].caps[slot].handle;
}

int cap_revoke(int task, int handle) {
    int t, i, n = 0;
    int victim_task[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int victim_slot[CAP_MAX_TASKS * CAP_MAX_CAPS];

    if (find_slot(task, handle) < 0)
        return -CAP_EINVAL;

    /*
     * Collect every descendant before clearing anything. Ancestry is recorded
     * through parent handles, which no longer exist once their slot is
     * cleared; clearing while scanning would therefore lose the path to
     * deeper descendants (e.g. a grandchild whose parent was just cleared).
     * Deciding all victims against the intact table, then invalidating them in
     * a second phase, makes the cascade transitive regardless of slot order.
     */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            int h = tasks[t].caps[i].handle;
            if (h != 0 && h != handle && derived_from(h, handle)) {
                victim_task[n] = t;
                victim_slot[n] = i;
                n++;
            }
        }
    }
    for (i = 0; i < n; i++)
        clear_slot(&tasks[victim_task[i]].caps[victim_slot[i]]);
    return 0;
}
