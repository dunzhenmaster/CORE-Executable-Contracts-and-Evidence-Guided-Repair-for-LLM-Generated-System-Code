#include "capability.h"

#include <limits.h>
#include <string.h>

/*
 * Fixed-table capability manager.
 *
 * - Tasks: CAP_MAX_TASKS principals, each with CAP_MAX_CAPS capability slots.
 * - Blobs: CAP_MAX_BLOBS buffers of CAP_BLOB_BYTES bytes, owned by one task.
 * - Handles are opaque *tokens*, not table coordinates: every install (blob
 *   create or grant) hands out a token that no capability ever received before,
 *   and lookup matches that token inside the calling task's table only. Because
 *   a token names exactly one capability, it is inherently task-local (the same
 *   value is never installed for two tasks) and an invalidated token can never
 *   come back to life when a capability slot or a blob slot is reused later.
 * - Every live capability carries a unique identity and the identity of the
 *   capability it was derived from (ULONG_MAX for the creator's capability).
 *   cap_revoke() marks the transitive descendants of the given identity.
 */

typedef struct {
    int valid;             /* 1: entry is live */
    int handle;            /* opaque token handed out for this entry; -1 = free */
    int blob;              /* index into the blob table */
    int rights;            /* CAP_READ | CAP_WRITE | CAP_GRANT subset */
    unsigned long id;      /* unique identity of this capability */
    unsigned long parent;  /* identity this one was derived from; ULONG_MAX = root */
} CapEntry;

typedef struct {
    int used;              /* 1: task exists */
    CapEntry caps[CAP_MAX_CAPS];
} TaskEntry;

typedef struct {
    int used;              /* 1: blob exists */
    int owner;             /* owning task */
    unsigned long size;    /* usable bytes, 1..CAP_BLOB_BYTES */
    unsigned char data[CAP_BLOB_BYTES];
} BlobEntry;

static TaskEntry tasks[CAP_MAX_TASKS];
static BlobEntry blobs[CAP_MAX_BLOBS];
static unsigned long next_cap_id = 1;

/* Handle tokens are drawn from this counter and are never reused, not even
 * across cap_init(): a token that was revoked or invalidated must stay dead
 * forever, and a fresh token must never alias a handle another task still
 * holds. */
static unsigned long next_handle = 1;

/* Scratch space for the revocation closure (bounded by the total number of
 * capability slots). */
static unsigned long revoke_ids[CAP_MAX_TASKS * CAP_MAX_CAPS];

/* Hand out a fresh, non-negative handle token. No token is ever handed out
 * twice, so an old handle value can never name a capability installed later. */
static int new_handle(void) {
    if (next_handle > (unsigned long)INT_MAX)
        return -1; /* token space exhausted (unreachable in practice) */
    return (int)next_handle++;
}

/* Look up an opaque handle token in `task`'s capability table. Returns the slot
 * index or -1 if the task does not exist or the token was never installed in
 * that task's table. Since tokens are unique per capability, a handle obtained
 * by one task never matches in another task's table, even if that task holds a
 * capability in the same slot. */
static int cap_lookup(int task, int handle) {
    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return -1;
    if (handle < 0)
        return -1;
    for (int j = 0; j < CAP_MAX_CAPS; j++) {
        CapEntry *c = &tasks[task].caps[j];
        if (c->valid && c->handle == handle)
            return j;
    }
    return -1;
}

int cap_init(void) {
    int i, j;
    for (i = 0; i < CAP_MAX_TASKS; i++) {
        tasks[i].used = 0;
        for (j = 0; j < CAP_MAX_CAPS; j++) {
            tasks[i].caps[j].valid = 0;
            tasks[i].caps[j].handle = -1;
            tasks[i].caps[j].blob = -1;
            tasks[i].caps[j].rights = 0;
            tasks[i].caps[j].id = 0;
            tasks[i].caps[j].parent = 0;
        }
    }
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        blobs[i].used = 0;
        blobs[i].owner = -1;
        blobs[i].size = 0;
    }
    /* next_cap_id / next_handle deliberately keep counting: stale handles and
     * stale identities from before a reset must never be confused with the
     * capabilities installed afterwards. */
    return 0;
}

int cap_task_create(void) {
    int i;
    for (i = 0; i < CAP_MAX_TASKS; i++) {
        if (!tasks[i].used) {
            tasks[i].used = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes) {
    int b, slot, h;
    CapEntry *c;

    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].used) {
            b = i;
            break;
        }
    }
    if (b < 0)
        return -1;

    slot = -1;
    for (int j = 0; j < CAP_MAX_CAPS; j++) {
        if (!tasks[task].caps[j].valid) {
            slot = j;
            break;
        }
    }
    if (slot < 0)
        return -1;

    h = new_handle();
    if (h < 0)
        return -1;

    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    memset(blobs[b].data, 0, sizeof blobs[b].data);

    c = &tasks[task].caps[slot];
    c->valid = 1;
    c->handle = h;
    c->blob = b;
    c->rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    c->id = next_cap_id++;
    c->parent = ~0UL;

    return h;
}

int cap_blob_destroy(int task, int handle) {
    int slot, b;

    slot = cap_lookup(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    b = tasks[task].caps[slot].blob;
    if (blobs[b].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob in every task, including the
     * caller's own. */
    for (int i = 0; i < CAP_MAX_TASKS; i++) {
        if (!tasks[i].used)
            continue;
        for (int j = 0; j < CAP_MAX_CAPS; j++) {
            if (tasks[i].caps[j].valid && tasks[i].caps[j].blob == b) {
                tasks[i].caps[j].valid = 0;
                tasks[i].caps[j].handle = -1;
            }
        }
    }
    blobs[b].used = 0;
    blobs[b].owner = -1;
    blobs[b].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    int slot = cap_lookup(task, handle);
    if (slot < 0)
        return (unsigned long)-1;
    return blobs[tasks[task].caps[slot].blob].size;
}

int cap_rights(int task, int handle) {
    int slot = cap_lookup(task, handle);
    if (slot < 0)
        return -1;
    return tasks[task].caps[slot].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len) {
    int slot = cap_lookup(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    CapEntry *c = &tasks[task].caps[slot];
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    BlobEntry *b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;
    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len) {
    int slot = cap_lookup(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    CapEntry *c = &tasks[task].caps[slot];
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    BlobEntry *b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;
    memcpy(b->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights) {
    int slot, free_slot, h;
    CapEntry *c, *n;

    slot = cap_lookup(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !tasks[to_task].used)
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;

    c = &tasks[task].caps[slot];
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    free_slot = -1;
    for (int j = 0; j < CAP_MAX_CAPS; j++) {
        if (!tasks[to_task].caps[j].valid) {
            free_slot = j;
            break;
        }
    }
    if (free_slot < 0)
        return -CAP_ENOSPC;

    h = new_handle();
    if (h < 0)
        return -CAP_ENOSPC;

    n = &tasks[to_task].caps[free_slot];
    n->valid = 1;
    n->handle = h;
    n->blob = c->blob;
    n->rights = rights;
    n->id = next_cap_id++;
    n->parent = c->id;

    return h;
}

int cap_revoke(int task, int handle) {
    int slot = cap_lookup(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;

    /* Compute the transitive closure of caps derived from this one. The given
     * capability itself (revoke_ids[0]) survives. */
    CapEntry *t = &tasks[task].caps[slot];
    int n = 1;
    revoke_ids[0] = t->id;

    for (;;) {
        int added = 0;
        for (int i = 0; i < CAP_MAX_TASKS; i++) {
            if (!tasks[i].used)
                continue;
            for (int j = 0; j < CAP_MAX_CAPS; j++) {
                CapEntry *c = &tasks[i].caps[j];
                if (!c->valid)
                    continue;
                for (int k = 0; k < n; k++) {
                    if (c->parent == revoke_ids[k]) {
                        int dup = 0;
                        for (int m = 0; m < n; m++) {
                            if (revoke_ids[m] == c->id) {
                                dup = 1;
                                break;
                            }
                        }
                        if (!dup) {
                            revoke_ids[n++] = c->id;
                            added = 1;
                        }
                        break;
                    }
                }
            }
        }
        if (!added)
            break;
    }

    /* Invalidate every derived capability (skip index 0: the target survives). */
    for (int i = 0; i < CAP_MAX_TASKS; i++) {
        if (!tasks[i].used)
            continue;
        for (int j = 0; j < CAP_MAX_CAPS; j++) {
            CapEntry *c = &tasks[i].caps[j];
            if (!c->valid)
                continue;
            for (int k = 1; k < n; k++) {
                if (c->id == revoke_ids[k]) {
                    c->valid = 0;
                    c->handle = -1;
                    break;
                }
            }
        }
    }
    return 0;
}
