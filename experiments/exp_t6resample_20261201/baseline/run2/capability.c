#include "capability.h"

/*
 * Capability-based object manager.
 *
 * All state lives in fixed tables below; no allocator, no threads, no signals.
 *
 * A handle is an opaque token: a monotonically increasing serial that is unique
 * for the lifetime of one initialisation.  A capability slot keeps its serial
 * even after it is invalidated, which lets derivation links be validated (a
 * stale link whose stored parent serial no longer matches the slot is ignored).
 */

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define CAP_SERIAL_MAX 0x7FFFFFFFUL
#define CAP_MAX_TOTAL (CAP_MAX_TASKS * CAP_MAX_CAPS)

typedef struct {
    int in_use;
    unsigned long serial;   /* handle token, also the derivation identity */
    int blob;
    unsigned long blob_gen;
    int rights;
    int has_parent;
    int p_task;
    int p_slot;
    unsigned long p_serial;
} cap_slot;

typedef struct {
    int in_use;
    int owner;
    unsigned long size;
    unsigned long gen;
    unsigned char data[CAP_BLOB_BYTES];
} blob_entry;

static cap_slot caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static blob_entry blobs[CAP_MAX_BLOBS];
static int task_used[CAP_MAX_TASKS];
static unsigned long next_serial;
static unsigned long next_blob_gen;

static int task_valid(int task) {
    if (task < 0 || task >= CAP_MAX_TASKS) return 0;
    return task_used[task] != 0;
}

static unsigned long new_serial(void) {
    next_serial++;
    if (next_serial == 0 || next_serial > CAP_SERIAL_MAX) next_serial = 1;
    return next_serial;
}

static int find_cap(int task, int handle, int *slot_out) {
    if (!task_valid(task)) return 0;
    if (handle < 0) return 0;
    {
        unsigned long h = (unsigned long)handle;
        int s;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[task][s].in_use && caps[task][s].serial == h) {
                if (slot_out) *slot_out = s;
                return 1;
            }
        }
    }
    return 0;
}

static int cap_blob_live(const cap_slot *c) {
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS) return 0;
    if (!blobs[c->blob].in_use) return 0;
    return blobs[c->blob].gen == c->blob_gen;
}

static int free_cap_slot(int task) {
    int s;
    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!caps[task][s].in_use) return s;
    }
    return -1;
}

/* Is the capability at (t,i) derived, directly or transitively, from the
 * capability identified by (root_task, root_slot, root_serial)? */
static int is_descendant(int t, int i, int root_task, int root_slot,
                         unsigned long root_serial) {
    int steps = CAP_MAX_TOTAL;
    while (steps-- > 0) {
        cap_slot *c = &caps[t][i];
        if (!c->has_parent) return 0;
        if (c->p_task < 0 || c->p_task >= CAP_MAX_TASKS ||
            c->p_slot < 0 || c->p_slot >= CAP_MAX_CAPS)
            return 0;
        if (caps[c->p_task][c->p_slot].serial != c->p_serial) return 0;
        if (c->p_task == root_task && c->p_slot == root_slot) {
            return caps[c->p_task][c->p_slot].serial == root_serial;
        }
        t = c->p_task;
        i = c->p_slot;
    }
    return 0;
}

int cap_init(void) {
    int t, s, b;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        task_used[t] = 0;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            caps[t][s].in_use = 0;
            caps[t][s].serial = 0;
            caps[t][s].blob = -1;
            caps[t][s].blob_gen = 0;
            caps[t][s].rights = 0;
            caps[t][s].has_parent = 0;
            caps[t][s].p_task = 0;
            caps[t][s].p_slot = 0;
            caps[t][s].p_serial = 0;
        }
    }
    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        unsigned long k;
        blobs[b].in_use = 0;
        blobs[b].owner = -1;
        blobs[b].size = 0;
        blobs[b].gen = 0;
        for (k = 0; k < CAP_BLOB_BYTES; k++) blobs[b].data[k] = 0;
    }
    next_serial = 0;
    next_blob_gen = 0;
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
    int b, s, i;
    unsigned long serial;

    if (!task_valid(task)) return -1;
    if (bytes < 1u || bytes > (unsigned long)CAP_BLOB_BYTES) return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!blobs[b].in_use) break;
    }
    if (b >= CAP_MAX_BLOBS) return -1;

    s = free_cap_slot(task);
    if (s < 0) return -1;

    blobs[b].in_use = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    next_blob_gen++;
    if (next_blob_gen == 0) next_blob_gen = 1;
    blobs[b].gen = next_blob_gen;
    for (i = 0; i < CAP_BLOB_BYTES; i++) blobs[b].data[i] = 0;

    serial = new_serial();
    caps[task][s].in_use = 1;
    caps[task][s].serial = serial;
    caps[task][s].blob = b;
    caps[task][s].blob_gen = blobs[b].gen;
    caps[task][s].rights = CAP_ALL_RIGHTS;
    caps[task][s].has_parent = 0;
    caps[task][s].p_task = 0;
    caps[task][s].p_slot = 0;
    caps[task][s].p_serial = 0;

    return (int)serial;
}

int cap_blob_destroy(int task, int handle) {
    int s, t, i, b;
    unsigned long gen;

    if (!task_valid(task)) return -CAP_EINVAL;
    if (!find_cap(task, handle, &s)) return -CAP_EINVAL;

    b = caps[task][s].blob;
    gen = caps[task][s].blob_gen;
    if (b < 0 || b >= CAP_MAX_BLOBS) return -CAP_EINVAL;
    if (!blobs[b].in_use || blobs[b].gen != gen) return -CAP_EINVAL;
    if (blobs[b].owner != task) return -CAP_EPERM;

    blobs[b].in_use = 0;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            if (caps[t][i].in_use && caps[t][i].blob == b &&
                caps[t][i].blob_gen == gen) {
                caps[t][i].in_use = 0;
            }
        }
    }
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    int s;
    if (!find_cap(task, handle, &s)) return (unsigned long)-1;
    if (!cap_blob_live(&caps[task][s])) return (unsigned long)-1;
    return blobs[caps[task][s].blob].size;
}

int cap_rights(int task, int handle) {
    int s;
    if (!find_cap(task, handle, &s)) return -1;
    if (!cap_blob_live(&caps[task][s])) return -1;
    return caps[task][s].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len) {
    int s;
    cap_slot *c;
    unsigned long size, i;
    unsigned char *out = (unsigned char *)dst;

    if (!task_valid(task)) return -CAP_EINVAL;
    if (!find_cap(task, handle, &s)) return -CAP_EINVAL;
    c = &caps[task][s];
    if (!(c->rights & CAP_READ)) return -CAP_EPERM;
    if (!cap_blob_live(c)) return -CAP_EINVAL;

    size = blobs[c->blob].size;
    if (off > size || len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (out == NULL) return -CAP_EFAULT;

    for (i = 0; i < len; i++) out[i] = blobs[c->blob].data[off + i];
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len) {
    int s;
    cap_slot *c;
    unsigned long size, i;
    const unsigned char *in = (const unsigned char *)src;

    if (!task_valid(task)) return -CAP_EINVAL;
    if (!find_cap(task, handle, &s)) return -CAP_EINVAL;
    c = &caps[task][s];
    if (!(c->rights & CAP_WRITE)) return -CAP_EPERM;
    if (!cap_blob_live(c)) return -CAP_EINVAL;

    size = blobs[c->blob].size;
    if (off > size || len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (in == NULL) return -CAP_EFAULT;

    for (i = 0; i < len; i++) blobs[c->blob].data[off + i] = in[i];
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights) {
    int s, dest;
    cap_slot *c;
    unsigned long serial;

    if (!task_valid(task)) return -CAP_EINVAL;
    if (!task_valid(to_task)) return -CAP_EINVAL;
    if (!find_cap(task, handle, &s)) return -CAP_EINVAL;

    if (rights == 0) return -CAP_EINVAL;
    if (rights & ~CAP_ALL_RIGHTS) return -CAP_EINVAL;

    c = &caps[task][s];
    if (!(c->rights & CAP_GRANT)) return -CAP_EPERM;
    if (rights & ~c->rights) return -CAP_EPERM;
    if (!cap_blob_live(c)) return -CAP_EINVAL;

    dest = free_cap_slot(to_task);
    if (dest < 0) return -CAP_ENOSPC;

    serial = new_serial();
    caps[to_task][dest].in_use = 1;
    caps[to_task][dest].serial = serial;
    caps[to_task][dest].blob = c->blob;
    caps[to_task][dest].blob_gen = c->blob_gen;
    caps[to_task][dest].rights = rights;
    caps[to_task][dest].has_parent = 1;
    caps[to_task][dest].p_task = task;
    caps[to_task][dest].p_slot = s;
    caps[to_task][dest].p_serial = c->serial;

    return (int)serial;
}

int cap_revoke(int task, int handle) {
    int s, t, i;
    unsigned long root_serial;

    if (!task_valid(task)) return -CAP_EINVAL;
    if (!find_cap(task, handle, &s)) return -CAP_EINVAL;

    root_serial = caps[task][s].serial;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            if (!caps[t][i].in_use) continue;
            if (t == task && i == s) continue;
            if (is_descendant(t, i, task, s, root_serial)) {
                caps[t][i].in_use = 0;
            }
        }
    }
    return 0;
}
