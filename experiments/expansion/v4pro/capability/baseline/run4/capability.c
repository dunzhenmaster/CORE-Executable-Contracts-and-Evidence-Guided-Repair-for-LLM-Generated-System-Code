#include "capability.h"

#include <string.h>

/*
 * Fixed-table, allocation-free implementation of the capability object
 * manager.  All bookkeeping lives in the static tables below.
 *
 * Handle layout (a token, not a raw index):
 *   bits [0..2]   slot in the issuing task's capability table
 *   bits [3..5]   the issuing task's id
 *   bits [6..29]  24-bit generation of that slot
 * The generation is bumped every time a slot is installed, revoked or
 * invalidated, so a stale handle can never become valid again even if the
 * slot (or a blob slot) is reused.  Encoding the task id makes a handle
 * obtained by one task a bad handle (-CAP_EINVAL) for every other task.
 */

/* ---- static state ---- */

static int task_valid[CAP_MAX_TASKS];           /* 1 if task id is live */

static unsigned char blob_data[CAP_MAX_BLOBS][CAP_BLOB_BYTES];

typedef struct {
    int owner;                 /* task id, -1 if the slot is free */
    unsigned long size;        /* usable bytes, 0..CAP_BLOB_BYTES */
    unsigned int gen;          /* bumped on every (re)use of the slot */
} blob_rec;

static blob_rec blobs[CAP_MAX_BLOBS];

typedef struct {
    int blob;                  /* blob slot, -1 if the cap is dead/free */
    unsigned int blob_gen;     /* blob generation captured at install */
    int rights;                /* CAP_READ|CAP_WRITE|CAP_GRANT subset */
    unsigned int gen;          /* handle generation, bumped on any change */
    unsigned int capid;        /* unique, immutable identity of this cap */
    int parent_task;           /* derivation link, for revocation */
    int parent_slot;
    unsigned int parent_capid; /* identity of the source capability */
} cap_rec;

static cap_rec caps[CAP_MAX_TASKS][CAP_MAX_CAPS];

static unsigned int next_capid;  /* monotonic capability identity source */

/* ---- helpers ---- */

/* Encode a capability token from its slot's generation, task and slot. */
static int make_handle(unsigned int gen, int task, int slot) {
    return (int)(gen << 6) | (task << 3) | slot;
}

/*
 * Resolve (task, handle) to a live capability slot, or NULL.
 * A handle is valid only for the task that received it.
 */
static cap_rec *lookup(int task, int handle) {
    if (task < 0 || task >= CAP_MAX_TASKS || !task_valid[task])
        return NULL;
    if (handle < 0)
        return NULL;

    unsigned int h = (unsigned int)handle;
    if (((h >> 3) & 7u) != (unsigned int)task)
        return NULL;

    unsigned int slot = h & 7u;
    unsigned int gen = (h >> 6) & 0xFFFFFFu;
    if (slot >= (unsigned int)CAP_MAX_CAPS)
        return NULL;

    cap_rec *c = &caps[task][slot];
    if (c->blob < 0 || c->gen != gen)
        return NULL;
    if (c->blob >= CAP_MAX_BLOBS)
        return NULL;

    blob_rec *b = &blobs[c->blob];
    if (b->owner < 0 || b->gen != c->blob_gen)
        return NULL;

    return c;
}

/*
 * Kill the capability in slot c: it becomes a bad handle.  The capid and
 * the derivation link are kept so that revocation walks over an already
 * dead intermediate still reach this cap's (already dead) descendants.
 */
static void kill_cap(cap_rec *c) {
    c->blob = -1;
    c->gen = (c->gen + 1u) & 0xFFFFFFu;
}

/* ---- public API ---- */

int cap_init(void) {
    memset(task_valid, 0, sizeof(task_valid));
    memset(blob_data, 0, sizeof(blob_data));
    memset(blobs, 0, sizeof(blobs));
    memset(caps, 0, sizeof(caps));

    for (int i = 0; i < CAP_MAX_BLOBS; i++)
        blobs[i].owner = -1;
    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int s = 0; s < CAP_MAX_CAPS; s++)
            caps[t][s].blob = -1;

    next_capid = 1;
    return 0;
}

int cap_task_create(void) {
    for (int i = 0; i < CAP_MAX_TASKS; i++)
        if (!task_valid[i]) {
            task_valid[i] = 1;
            return i;
        }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes) {
    if (task < 0 || task >= CAP_MAX_TASKS || !task_valid[task])
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    int bslot = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++)
        if (blobs[i].owner < 0) {
            bslot = i;
            break;
        }
    if (bslot < 0)
        return -1;

    int cslot = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++)
        if (caps[task][i].blob < 0) {
            cslot = i;
            break;
        }
    if (cslot < 0)
        return -1;

    blobs[bslot].owner = task;
    blobs[bslot].size = bytes;
    blobs[bslot].gen++;

    cap_rec *c = &caps[task][cslot];
    c->blob = bslot;
    c->blob_gen = blobs[bslot].gen;
    c->rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    c->gen = (c->gen + 1u) & 0xFFFFFFu;
    c->capid = next_capid++;
    c->parent_task = -1;
    c->parent_slot = -1;
    c->parent_capid = 0;

    return make_handle(c->gen, task, cslot);
}

int cap_blob_destroy(int task, int handle) {
    cap_rec *c = lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;

    int bslot = c->blob;
    if (blobs[bslot].owner != task)
        return -CAP_EPERM;

    unsigned int bgen = blobs[bslot].gen;
    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            cap_rec *d = &caps[t][s];
            if (d->blob == bslot && d->blob_gen == bgen)
                kill_cap(d);
        }

    blobs[bslot].owner = -1;
    blobs[bslot].size = 0;
    blobs[bslot].gen++;
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    cap_rec *c = lookup(task, handle);
    if (!c)
        return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle) {
    cap_rec *c = lookup(task, handle);
    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len) {
    cap_rec *c = lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    blob_rec *b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, blob_data[c->blob] + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len) {
    cap_rec *c = lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    blob_rec *b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(blob_data[c->blob] + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights) {
    cap_rec *c = lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;

    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !task_valid[to_task])
        return -CAP_EINVAL;

    int cslot = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++)
        if (caps[to_task][i].blob < 0) {
            cslot = i;
            break;
        }
    if (cslot < 0)
        return -CAP_ENOSPC;

    cap_rec *d = &caps[to_task][cslot];
    d->blob = c->blob;
    d->blob_gen = c->blob_gen;
    d->rights = rights;
    d->gen = (d->gen + 1u) & 0xFFFFFFu;
    d->capid = next_capid++;
    d->parent_task = task;
    d->parent_slot = (handle & 7);
    d->parent_capid = c->capid;

    return make_handle(d->gen, to_task, cslot);
}

int cap_revoke(int task, int handle) {
    cap_rec *c = lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;

    unsigned int src_capid = c->capid;

    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            cap_rec *d = &caps[t][s];
            if (d->blob < 0)
                continue;

            /* Walk the derivation chain via immutable capids. */
            int pt = d->parent_task;
            int ps = d->parent_slot;
            unsigned int pc = d->parent_capid;
            while (pt >= 0 && pt < CAP_MAX_TASKS &&
                   ps >= 0 && ps < CAP_MAX_CAPS) {
                cap_rec *p = &caps[pt][ps];
                if (p->capid != pc)
                    break; /* link stale: parent slot was reused */
                if (pc == src_capid) {
                    kill_cap(d);
                    break;
                }
                pt = p->parent_task;
                ps = p->parent_slot;
                pc = p->parent_capid;
            }
        }

    return 0;
}
