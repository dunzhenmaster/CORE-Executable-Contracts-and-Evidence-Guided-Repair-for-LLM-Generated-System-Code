#include "capability.h"

#include <string.h>

/*
 * Self-contained capability object manager.
 *
 * Handles are opaque tokens, never raw slot indices: a handle packs the owning
 * task id, the slot index and a generation counter. A call validates all three,
 * so a handle is only ever usable by the task it was issued to and never becomes
 * valid again once its slot is invalidated, revoked-by-destruction or reused.
 *
 * Derivation is tracked with a global, never-reused node id per installed
 * capability plus the node id of the capability it was granted from. That makes
 * transitive revocation a simple parent-chain walk.
 */

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

#define CAP_GEN_BITS 24
#define CAP_GEN_MASK ((1u << CAP_GEN_BITS) - 1u)

typedef struct cap_slot {
    int active;
    int blob;          /* index into blobs[] */
    int rights;
    unsigned gen;      /* generation this handle value carries */
    unsigned node;     /* unique node id of this capability */
    unsigned parent;   /* node id it was derived from; 0 for a root */
} cap_slot;

typedef struct blob_rec {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_rec;

static int task_used[CAP_MAX_TASKS];
static blob_rec blobs[CAP_MAX_BLOBS];
static cap_slot caps[CAP_MAX_TASKS][CAP_MAX_CAPS];

/* Never reset by cap_init(): keeps old handle values dead across a reset and
 * keeps node ids from aliasing. */
static unsigned next_node = 1;
static unsigned next_gen = 1;

static unsigned fresh_gen(void) {
    unsigned g = next_gen++ & CAP_GEN_MASK;
    if (g == 0) g = next_gen++ & CAP_GEN_MASK; /* keep 0 out of play */
    return g;
}

static unsigned fresh_node(void) {
    return next_node++;
}

static int make_handle(int task, int slot, unsigned gen) {
    return (task << 28) | (slot << 24) | (int)(gen & CAP_GEN_MASK);
}

static cap_slot *lookup(int task, int handle) {
    int htask, slot;
    unsigned gen;
    cap_slot *c;

    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task]) return NULL;
    if (handle < 0) return NULL;

    gen = (unsigned)handle & CAP_GEN_MASK;
    htask = (handle >> 28) & 0xF;
    slot = (handle >> 24) & 0xF;

    if (htask != task) return NULL;
    if (slot >= CAP_MAX_CAPS) return NULL;

    c = &caps[task][slot];
    if (!c->active) return NULL;
    if (c->gen != gen) return NULL;
    return c;
}

static int free_cap_slot(int task) {
    int s;
    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!caps[task][s].active) return s;
    }
    return -1;
}

static int free_blob_slot(void) {
    int b;
    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!blobs[b].used) return b;
    }
    return -1;
}

int cap_init(void) {
    int t, s, b;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        task_used[t] = 0;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            memset(&caps[t][s], 0, sizeof caps[t][s]);
        }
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
    int slot, b;
    cap_slot *c;

    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task]) return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES) return -1;

    if (free_cap_slot(task) < 0) return -1;
    b = free_blob_slot();
    if (b < 0) return -1;

    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    memset(blobs[b].data, 0, sizeof blobs[b].data);

    slot = free_cap_slot(task);
    c = &caps[task][slot];
    memset(c, 0, sizeof *c);
    c->active = 1;
    c->blob = b;
    c->rights = CAP_ALL_RIGHTS;
    c->gen = fresh_gen();
    c->node = fresh_node();
    c->parent = 0;

    return make_handle(task, slot, c->gen);
}

int cap_blob_destroy(int task, int handle) {
    cap_slot *c = lookup(task, handle);
    int b, t, s;

    if (c == NULL) return -CAP_EINVAL;
    b = c->blob;
    if (blobs[b].owner != task) return -CAP_EPERM;

    /* Invalidate every capability on this blob in every task; the bumped
     * generation makes the old handle values permanently unusable. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].active && caps[t][s].blob == b) {
                caps[t][s].active = 0;
                caps[t][s].gen = fresh_gen();
                caps[t][s].parent = 0;
                caps[t][s].node = 0;
            }
        }
    }

    blobs[b].used = 0;
    blobs[b].owner = -1;
    blobs[b].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    cap_slot *c = lookup(task, handle);
    if (c == NULL) return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle) {
    cap_slot *c = lookup(task, handle);
    if (c == NULL) return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len) {
    cap_slot *c = lookup(task, handle);
    unsigned long size;

    if (c == NULL) return -CAP_EINVAL;
    if (!(c->rights & CAP_READ)) return -CAP_EPERM;

    size = blobs[c->blob].size;
    if (off > size) return -CAP_EFAULT;
    if (len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (dst == NULL) return -CAP_EFAULT;

    memcpy(dst, blobs[c->blob].data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len) {
    cap_slot *c = lookup(task, handle);
    unsigned long size;

    if (c == NULL) return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE)) return -CAP_EPERM;

    size = blobs[c->blob].size;
    if (off > size) return -CAP_EFAULT;
    if (len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (src == NULL) return -CAP_EFAULT;

    memcpy(blobs[c->blob].data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights) {
    cap_slot *c = lookup(task, handle);
    int slot;
    cap_slot *n;

    if (c == NULL) return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0) return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT)) return -CAP_EPERM;
    if ((rights & ~c->rights) != 0) return -CAP_EPERM;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !task_used[to_task])
        return -CAP_EINVAL;

    slot = free_cap_slot(to_task);
    if (slot < 0) return -CAP_ENOSPC;

    n = &caps[to_task][slot];
    memset(n, 0, sizeof *n);
    n->active = 1;
    n->blob = c->blob;
    n->rights = rights;
    n->gen = fresh_gen();
    n->node = fresh_node();
    n->parent = c->node;

    return make_handle(to_task, slot, n->gen);
}

int cap_revoke(int task, int handle) {
    cap_slot *c = lookup(task, handle);
    unsigned target;
    unsigned node_id[CAP_MAX_TASKS * CAP_MAX_CAPS];
    unsigned parent_id[CAP_MAX_TASKS * CAP_MAX_CAPS];
    cap_slot *ptr[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int kill[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int n = 0, changed, i, j, t, s;

    if (c == NULL) return -CAP_EINVAL;
    target = c->node;

    /* Snapshot the live derivation tree so revocation does not depend on the
     * order in which slots are visited. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            cap_slot *o = &caps[t][s];
            if (!o->active) continue;
            node_id[n] = o->node;
            parent_id[n] = o->parent;
            ptr[n] = o;
            kill[n] = 0;
            n++;
        }
    }

    /* Fixpoint reachability: everything derived from the target, transitively. */
    do {
        changed = 0;
        for (i = 0; i < n; i++) {
            if (kill[i] || parent_id[i] == 0) continue;
            if (parent_id[i] == target) {
                kill[i] = 1;
                changed = 1;
                continue;
            }
            for (j = 0; j < n; j++) {
                if (j != i && node_id[j] == parent_id[i] && kill[j]) {
                    kill[i] = 1;
                    changed = 1;
                    break;
                }
            }
        }
    } while (changed);

    for (i = 0; i < n; i++) {
        if (!kill[i]) continue;
        ptr[i]->active = 0;
        ptr[i]->gen = fresh_gen();
        ptr[i]->parent = 0;
        ptr[i]->node = 0;
    }
    return 0;
}
