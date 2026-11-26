/*
 * Capability-based object manager (microkernel style).
 *
 * Implementation notes
 * --------------------
 * - All state lives in fixed static tables; no dynamic allocation, threads,
 *   or signals are used.
 * - Handles are opaque tokens that encode (cap slot, task id, stamp).  The
 *   task id inside the handle makes a handle issued to one task unusable by
 *   another task, even if the other task holds a capability in the same slot.
 * - `stamp` is drawn from a monotonic counter that is never reset (not even
 *   by cap_init).  Every allocation event mints a fresh stamp, so a handle
 *   whose slot is later reused (or whose blob slot is reused after destroy)
 *   can never validate again: the recorded stamps no longer match.
 * - Capabilities remember their parent (task, slot, stamp); cap_revoke marks
 *   every capability whose ancestor chain reaches the target, then frees the
 *   marked slots.  Destroying a blob frees the blob slot and every capability
 *   that references it in every task.
 */

#include <string.h>

#include "capability.h"

/* Stamp occupies handle bits 8..30, so handles stay positive ints. */
#define CAP_STAMP_LIMIT (1UL << 23)

typedef struct {
    int in_use;
    int owner;             /* owning task id */
    unsigned long stamp;   /* minted when the slot was (re)allocated */
    unsigned long size;    /* usable bytes: [0, size) */
} cap_blob_t;

typedef struct {
    int in_use;
    unsigned long stamp;       /* minted when the slot was (re)allocated */
    int blob_slot;
    unsigned long blob_stamp;  /* blob stamp at install time */
    int rights;
    int has_parent;
    int parent_task;
    int parent_slot;
    unsigned long parent_stamp;
} cap_cap_t;

typedef struct {
    int active;
    cap_cap_t caps[CAP_MAX_CAPS];
} cap_task_t;

static cap_task_t cap_tasks[CAP_MAX_TASKS];
static cap_blob_t cap_blobs[CAP_MAX_BLOBS];
static unsigned char cap_store[CAP_MAX_BLOBS][CAP_BLOB_BYTES];

/* Monotonic allocation stamp; deliberately not reset by cap_init(). */
static unsigned long cap_stamp_counter;

static unsigned long cap_next_stamp(void) {
    cap_stamp_counter++;
    if (cap_stamp_counter >= CAP_STAMP_LIMIT)
        cap_stamp_counter = 1; /* 0 is never minted */
    return cap_stamp_counter;
}

static int cap_handle_make(int task, int slot, unsigned long stamp) {
    return (int)(((stamp & (CAP_STAMP_LIMIT - 1)) << 8)
                 | ((unsigned long)task << 4)
                 | (unsigned long)slot);
}

typedef struct {
    int task;
    int slot;
    unsigned long stamp;
    cap_cap_t *cap;
    int blob_slot;
} cap_ref_t;

/* Validate (task, handle) and resolve it to a live capability on a live blob.
 * A handle minted for another task, a reused slot, a revoked capability, or a
 * capability whose blob was destroyed all fail here. */
static int cap_resolve(int task, int handle, cap_ref_t *ref) {
    if (task < 0 || task >= CAP_MAX_TASKS)
        return 0;
    if (!cap_tasks[task].active)
        return 0;
    if (handle < 0)
        return 0;

    unsigned long h = (unsigned long)handle;
    unsigned long h_slot = h & 0xFUL;
    unsigned long h_task = (h >> 4) & 0xFUL;
    unsigned long h_stamp = (h >> 8) & (CAP_STAMP_LIMIT - 1);

    if (h_task != (unsigned long)task)
        return 0;
    if (h_slot >= (unsigned long)CAP_MAX_CAPS)
        return 0;

    cap_cap_t *c = &cap_tasks[task].caps[h_slot];
    if (!c->in_use || c->stamp != h_stamp)
        return 0;
    if (c->blob_slot < 0 || c->blob_slot >= CAP_MAX_BLOBS)
        return 0;

    cap_blob_t *b = &cap_blobs[c->blob_slot];
    if (!b->in_use || b->stamp != c->blob_stamp)
        return 0;

    ref->task = task;
    ref->slot = (int)h_slot;
    ref->stamp = h_stamp;
    ref->cap = c;
    ref->blob_slot = c->blob_slot;
    return 1;
}

int cap_init(void) {
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        cap_tasks[t].active = 0;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            cap_cap_t *c = &cap_tasks[t].caps[s];
            c->in_use = 0;
            c->stamp = 0;
            c->blob_slot = -1;
            c->blob_stamp = 0;
            c->rights = 0;
            c->has_parent = 0;
            c->parent_task = -1;
            c->parent_slot = -1;
            c->parent_stamp = 0;
        }
    }
    for (int b = 0; b < CAP_MAX_BLOBS; b++) {
        cap_blobs[b].in_use = 0;
        cap_blobs[b].owner = -1;
        cap_blobs[b].stamp = 0;
        cap_blobs[b].size = 0;
    }
    return 0;
}

int cap_task_create(void) {
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!cap_tasks[t].active) {
            cap_tasks[t].active = 1;
            for (int s = 0; s < CAP_MAX_CAPS; s++)
                cap_tasks[t].caps[s].in_use = 0;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes) {
    if (task < 0 || task >= CAP_MAX_TASKS || !cap_tasks[task].active)
        return -1;
    if (bytes < 1 || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    int bslot = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!cap_blobs[i].in_use) {
            bslot = i;
            break;
        }
    }
    int cslot = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!cap_tasks[task].caps[i].in_use) {
            cslot = i;
            break;
        }
    }
    if (bslot < 0 || cslot < 0)
        return -1;

    cap_blob_t *b = &cap_blobs[bslot];
    b->in_use = 1;
    b->owner = task;
    b->size = bytes;
    b->stamp = cap_next_stamp();

    cap_cap_t *c = &cap_tasks[task].caps[cslot];
    c->in_use = 1;
    c->stamp = cap_next_stamp();
    c->blob_slot = bslot;
    c->blob_stamp = b->stamp;
    c->rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    c->has_parent = 0;
    c->parent_task = -1;
    c->parent_slot = -1;
    c->parent_stamp = 0;

    return cap_handle_make(task, cslot, c->stamp);
}

int cap_blob_destroy(int task, int handle) {
    cap_ref_t ref;
    if (!cap_resolve(task, handle, &ref))
        return -CAP_EINVAL;

    cap_blob_t *b = &cap_blobs[ref.blob_slot];
    if (b->owner != task)
        return -CAP_EPERM;

    /* Every capability on this blob, in every task, dies with it. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            cap_cap_t *c = &cap_tasks[t].caps[s];
            if (c->in_use && c->blob_slot == ref.blob_slot)
                c->in_use = 0;
        }
    }
    b->in_use = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    cap_ref_t ref;
    if (!cap_resolve(task, handle, &ref))
        return (unsigned long)-1;
    return cap_blobs[ref.blob_slot].size;
}

int cap_rights(int task, int handle) {
    cap_ref_t ref;
    if (!cap_resolve(task, handle, &ref))
        return -1;
    return ref.cap->rights;
}

static long cap_transfer(int task, int handle, unsigned long off,
                         void *buf, unsigned long len, int want_write) {
    cap_ref_t ref;
    if (!cap_resolve(task, handle, &ref))
        return -CAP_EINVAL;

    int need = want_write ? CAP_WRITE : CAP_READ;
    if ((ref.cap->rights & need) == 0)
        return -CAP_EPERM;

    cap_blob_t *b = &cap_blobs[ref.blob_slot];
    if (off > b->size)
        return -CAP_EFAULT;
    if (len > b->size - off) /* also covers off + len > size, no overflow */
        return -CAP_EFAULT;
    if (len == 0)
        return 0; /* transfers nothing, pointer not examined */
    if (buf == NULL)
        return -CAP_EFAULT;

    unsigned char *base = cap_store[ref.blob_slot] + (size_t)off;
    if (want_write)
        memcpy(base, buf, (size_t)len);
    else
        memcpy(buf, base, (size_t)len);
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len) {
    return cap_transfer(task, handle, off, dst, len, 0);
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len) {
    return cap_transfer(task, handle, off, (void *)src, len, 1);
}

int cap_grant(int task, int handle, int to_task, int rights) {
    cap_ref_t ref;
    if (!cap_resolve(task, handle, &ref))
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !cap_tasks[to_task].active)
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;

    if ((ref.cap->rights & CAP_GRANT) == 0)
        return -CAP_EPERM;
    if ((rights & ~ref.cap->rights) != 0)
        return -CAP_EPERM;

    int cslot = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!cap_tasks[to_task].caps[i].in_use) {
            cslot = i;
            break;
        }
    }
    if (cslot < 0)
        return -CAP_ENOSPC;

    cap_cap_t *c = &cap_tasks[to_task].caps[cslot];
    c->in_use = 1;
    c->stamp = cap_next_stamp();
    c->blob_slot = ref.blob_slot;
    c->blob_stamp = cap_blobs[ref.blob_slot].stamp;
    c->rights = rights;
    c->has_parent = 1;
    c->parent_task = ref.task;
    c->parent_slot = ref.slot;
    c->parent_stamp = ref.stamp;

    return cap_handle_make(to_task, cslot, c->stamp);
}

int cap_revoke(int task, int handle) {
    cap_ref_t ref;
    if (!cap_resolve(task, handle, &ref))
        return -CAP_EINVAL;

    /* Phase 1: mark every capability whose ancestor chain reaches the target.
     * The target itself is never marked (the walk starts at each cap's
     * parent), so it survives. */
    unsigned char doomed[CAP_MAX_TASKS][CAP_MAX_CAPS];
    memset(doomed, 0, sizeof doomed);

    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            cap_cap_t *c = &cap_tasks[t].caps[s];
            if (!c->in_use || !c->has_parent)
                continue;

            int pt = c->parent_task;
            int ps = c->parent_slot;
            unsigned long pst = c->parent_stamp;
            for (int guard = 0; guard < CAP_MAX_TASKS * CAP_MAX_CAPS; guard++) {
                if (pt == ref.task && ps == ref.slot && pst == ref.stamp) {
                    doomed[t][s] = 1;
                    break;
                }
                if (pt < 0 || pt >= CAP_MAX_TASKS || ps < 0 || ps >= CAP_MAX_CAPS)
                    break;
                cap_cap_t *p = &cap_tasks[pt].caps[ps];
                if (!p->in_use || p->stamp != pst || !p->has_parent)
                    break;
                pt = p->parent_task;
                ps = p->parent_slot;
                pst = p->parent_stamp;
            }
        }
    }

    /* Phase 2: invalidate, now that no chain is being walked. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            if (doomed[t][s])
                cap_tasks[t].caps[s].in_use = 0;
        }
    }
    return 0;
}
