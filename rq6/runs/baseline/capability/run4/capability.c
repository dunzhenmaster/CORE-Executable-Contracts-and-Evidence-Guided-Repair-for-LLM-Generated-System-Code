#include "capability.h"

#include <string.h>

/*
 * A small capability-based object manager.  All state lives in fixed tables;
 * no allocation, threads, signals or atomics are used.
 *
 * Handle layout (31 bits, non-negative int):
 *
 *     [ serial : 25 ][ task : 3 ][ slot : 3 ]
 *
 * The serial is drawn from a monotonic counter each time a slot is installed,
 * so a handle value is never reissued for a reused slot and a stale handle can
 * never become valid again.  The task id is embedded so that passing a handle
 * to the wrong task is always a bad handle, even when that task has a
 * capability in the same slot.
 */

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

#define HANDLE_SLOT_BITS 3
#define HANDLE_TASK_BITS 3
#define HANDLE_SERIAL_SHIFT (HANDLE_SLOT_BITS + HANDLE_TASK_BITS)
#define HANDLE_SLOT_MASK ((1u << HANDLE_SLOT_BITS) - 1u)
#define HANDLE_TASK_MASK ((1u << HANDLE_TASK_BITS) - 1u)
#define HANDLE_SERIAL_MASK ((1u << (31 - HANDLE_SERIAL_SHIFT)) - 1u)

#define CAP_NONE (-1)

typedef struct {
    int used;
    int owner;
    unsigned long size;
} blob_t;

typedef struct {
    int used;
    int blob;               /* index into g_blobs */
    int rights;
    int parent_task;        /* CAP_NONE for a root capability */
    int parent_slot;
    unsigned int parent_serial;
} cap_t;

static int g_task_used[CAP_MAX_TASKS];
static blob_t g_blobs[CAP_MAX_BLOBS];
static unsigned char g_blob_data[CAP_MAX_BLOBS][CAP_BLOB_BYTES];
static cap_t g_caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static unsigned int g_cap_serial[CAP_MAX_TASKS][CAP_MAX_CAPS];
static unsigned int g_next_serial = 1;

static int task_valid(int task) {
    return task >= 0 && task < CAP_MAX_TASKS && g_task_used[task];
}

static int install_cap(int task, int slot, int blob, int rights,
                       int parent_task, int parent_slot,
                       unsigned int parent_serial) {
    cap_t *c = &g_caps[task][slot];
    unsigned int serial = g_next_serial;

    c->used = 1;
    c->blob = blob;
    c->rights = rights;
    c->parent_task = parent_task;
    c->parent_slot = parent_slot;
    c->parent_serial = parent_serial;
    g_cap_serial[task][slot] = serial;

    g_next_serial = (unsigned int)((g_next_serial + 1u) & HANDLE_SERIAL_MASK);
    if (g_next_serial == 0u)
        g_next_serial = 1u;

    return (int)((serial << HANDLE_SERIAL_SHIFT) |
                 ((unsigned int)task << HANDLE_SLOT_BITS) |
                 (unsigned int)slot);
}

/* Resolve a handle for a task.  Returns the capability slot or NULL. */
static cap_t *resolve_cap(int task, int handle, int *out_slot) {
    unsigned int h;
    int slot;
    int htask;
    unsigned int serial;
    cap_t *c;

    if (!task_valid(task))
        return NULL;
    if (handle < 0)
        return NULL;

    h = (unsigned int)handle;
    slot = (int)(h & HANDLE_SLOT_MASK);
    htask = (int)((h >> HANDLE_SLOT_BITS) & HANDLE_TASK_MASK);
    serial = h >> HANDLE_SERIAL_SHIFT;

    if (htask != task || slot >= CAP_MAX_CAPS || serial == 0u)
        return NULL;

    c = &g_caps[task][slot];
    if (!c->used || g_cap_serial[task][slot] != serial)
        return NULL;

    if (out_slot)
        *out_slot = slot;
    return c;
}

int cap_init(void) {
    int t;
    int s;
    int b;

    for (t = 0; t < CAP_MAX_TASKS; t++)
        g_task_used[t] = 0;

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        g_blobs[b].used = 0;
        g_blobs[b].owner = CAP_NONE;
        g_blobs[b].size = 0;
    }

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            g_caps[t][s].used = 0;
            g_caps[t][s].blob = CAP_NONE;
            g_caps[t][s].rights = 0;
            g_caps[t][s].parent_task = CAP_NONE;
            g_caps[t][s].parent_slot = CAP_NONE;
            g_caps[t][s].parent_serial = 0;
            g_cap_serial[t][s] = 0;
        }
    }

    /* g_next_serial deliberately keeps advancing so that no handle value
     * issued before cap_init() is ever reissued afterwards. */
    return 0;
}

int cap_task_create(void) {
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_task_used[t]) {
            g_task_used[t] = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes) {
    int bslot = CAP_NONE;
    int cslot = CAP_NONE;
    int b;
    int s;

    if (!task_valid(task))
        return -1;
    if (bytes < 1 || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!g_blobs[b].used) {
            bslot = b;
            break;
        }
    }
    if (bslot == CAP_NONE)
        return -1;

    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_caps[task][s].used) {
            cslot = s;
            break;
        }
    }
    if (cslot == CAP_NONE)
        return -1;

    g_blobs[bslot].used = 1;
    g_blobs[bslot].owner = task;
    g_blobs[bslot].size = bytes;

    return install_cap(task, cslot, bslot, CAP_ALL_RIGHTS,
                       CAP_NONE, CAP_NONE, 0u);
}

int cap_blob_destroy(int task, int handle) {
    cap_t *c;
    int b;
    int t;
    int s;

    c = resolve_cap(task, handle, NULL);
    if (!c)
        return -CAP_EINVAL;

    b = c->blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !g_blobs[b].used)
        return -CAP_EINVAL;

    if (g_blobs[b].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob, in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            cap_t *x = &g_caps[t][s];
            if (x->used && x->blob == b) {
                x->used = 0;
                x->blob = CAP_NONE;
                x->rights = 0;
                x->parent_task = CAP_NONE;
                x->parent_slot = CAP_NONE;
                x->parent_serial = 0;
            }
        }
    }

    g_blobs[b].used = 0;
    g_blobs[b].owner = CAP_NONE;
    g_blobs[b].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    cap_t *c = resolve_cap(task, handle, NULL);
    int b;

    if (!c)
        return (unsigned long)-1;

    b = c->blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !g_blobs[b].used)
        return (unsigned long)-1;

    return g_blobs[b].size;
}

int cap_rights(int task, int handle) {
    cap_t *c = resolve_cap(task, handle, NULL);

    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len) {
    cap_t *c = resolve_cap(task, handle, NULL);
    int b;
    blob_t *blob;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    b = c->blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !g_blobs[b].used)
        return -CAP_EINVAL;
    blob = &g_blobs[b];

    if (off > blob->size || len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!dst)
        return -CAP_EFAULT;

    memcpy(dst, g_blob_data[b] + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len) {
    cap_t *c = resolve_cap(task, handle, NULL);
    int b;
    blob_t *blob;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    b = c->blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !g_blobs[b].used)
        return -CAP_EINVAL;
    blob = &g_blobs[b];

    if (off > blob->size || len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!src)
        return -CAP_EFAULT;

    memcpy(g_blob_data[b] + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights) {
    cap_t *c;
    int from_slot;
    int b;
    int s;
    int slot = CAP_NONE;
    unsigned int parent_serial;

    c = resolve_cap(task, handle, &from_slot);
    if (!c)
        return -CAP_EINVAL;

    if (!task_valid(to_task))
        return -CAP_EINVAL;

    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;

    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;

    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    b = c->blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !g_blobs[b].used)
        return -CAP_EINVAL;

    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_caps[to_task][s].used) {
            slot = s;
            break;
        }
    }
    if (slot == CAP_NONE)
        return -CAP_ENOSPC;

    parent_serial = g_cap_serial[task][from_slot];
    return install_cap(to_task, slot, b, rights,
                       task, from_slot, parent_serial);
}

int cap_revoke(int task, int handle) {
    cap_t *c;
    int target_slot;
    int target_task = task;
    unsigned int target_serial;
    unsigned char doomed[CAP_MAX_TASKS][CAP_MAX_CAPS];
    int t;
    int s;
    int i;
    int j;

    c = resolve_cap(task, handle, &target_slot);
    if (!c)
        return -CAP_EINVAL;

    target_serial = g_cap_serial[target_task][target_slot];

    for (i = 0; i < CAP_MAX_TASKS; i++)
        for (j = 0; j < CAP_MAX_CAPS; j++)
            doomed[i][j] = 0;

    /*
     * Mark every capability whose parent chain reaches the target.  The
     * target itself is not marked; only things derived from it.
     */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            int pt;
            int ps;
            unsigned int pg;
            int steps = 0;

            if (!g_caps[t][s].used)
                continue;
            if (t == target_task && s == target_slot)
                continue;

            pt = g_caps[t][s].parent_task;
            ps = g_caps[t][s].parent_slot;
            pg = g_caps[t][s].parent_serial;

            while (pt != CAP_NONE && steps++ < CAP_MAX_TASKS * CAP_MAX_CAPS) {
                if (pt < 0 || pt >= CAP_MAX_TASKS ||
                    ps < 0 || ps >= CAP_MAX_CAPS)
                    break;
                if (pt == target_task && ps == target_slot &&
                    pg == target_serial) {
                    doomed[t][s] = 1;
                    break;
                }
                if (!g_caps[pt][ps].used)
                    break;
                {
                    int npt = g_caps[pt][ps].parent_task;
                    int nps = g_caps[pt][ps].parent_slot;
                    unsigned int npg = g_caps[pt][ps].parent_serial;
                    pt = npt;
                    ps = nps;
                    pg = npg;
                }
            }
        }
    }

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (doomed[t][s]) {
                cap_t *x = &g_caps[t][s];
                x->used = 0;
                x->blob = CAP_NONE;
                x->rights = 0;
                x->parent_task = CAP_NONE;
                x->parent_slot = CAP_NONE;
                x->parent_serial = 0;
            }
        }
    }

    return 0;
}
