/*
 * capability.c -- capability-based object manager.
 *
 * Storage is entirely static: no allocator, no threads, no signals, no I/O.
 *
 * Handle encoding
 * ---------------
 * A handle is an opaque token, not a table index.  It packs three fields:
 *
 *     handle = (seq * CAP_MAX_CAPS + slot) * CAP_MAX_TASKS + task
 *
 * where `seq` is a globally monotonic nonce handed out every time a capability
 * slot is (re)filled.  A slot remembers the exact handle value that currently
 * names it, so a handle is only accepted when the decoded task matches the
 * caller, the decoded slot is in range, the slot is occupied, and the stored
 * handle equals the token bit for bit.  Because every installation burns a fresh
 * nonce, a token from a freed slot (revoked, or invalidated by blob destruction)
 * can never match a later occupant of the same slot: dead handles stay dead even
 * though slots are reused.
 *
 * Lineage
 * -------
 * Each slot stores its parent capability as (task, slot).  cap_grant installs a
 * child of the caller's slot; the creating capability of a blob is a root.
 * cap_revoke marks the transitive closure of the parent relation (walking the
 * ancestor chain of every live slot) and then frees the marked slots, so no
 * freed slot is ever inspected while the tree is being walked.
 */

#include "capability.h"

#include <string.h>

/*
 * Largest nonce such that the resulting handle still fits in a non-negative int:
 * (SEQ_MAX * CAP_MAX_CAPS + CAP_MAX_CAPS - 1) * CAP_MAX_TASKS + CAP_MAX_TASKS - 1
 * = 33554431 * 48 + 47 <= INT_MAX.
 */
#define SEQ_MAX 33554431UL

struct cap_slot {
    int used;
    int blob;        /* blob index this capability designates */
    int rights;      /* CAP_READ | CAP_WRITE | CAP_GRANT subset */
    int handle;      /* the handle value currently naming this slot */
    int parent_task; /* parent capability, or -1 for a root capability */
    int parent_slot;
};

struct blob {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct cap_slot g_caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static struct blob g_blobs[CAP_MAX_BLOBS];
static int g_task_used[CAP_MAX_TASKS];
static unsigned long g_seq; /* nonce source, 1 .. SEQ_MAX */

int cap_init(void) {
    memset(g_caps, 0, sizeof g_caps);
    memset(g_blobs, 0, sizeof g_blobs);
    memset(g_task_used, 0, sizeof g_task_used);
    g_seq = 0;
    return 0;
}

int cap_task_create(void) {
    for (int i = 0; i < CAP_MAX_TASKS; i++) {
        if (!g_task_used[i]) {
            g_task_used[i] = 1;
            return i;
        }
    }
    return -1;
}

static void slot_free(int task, int slot) {
    g_caps[task][slot].used = 0;
    g_caps[task][slot].handle = -1;
    g_caps[task][slot].parent_task = -1;
    g_caps[task][slot].parent_slot = -1;
    g_caps[task][slot].blob = -1;
    g_caps[task][slot].rights = 0;
}

/* Install a capability in `task`'s table.  Returns the handle or -CAP_ENOSPC. */
static int cap_install(int task, int blob, int rights, int parent_task, int parent_slot) {
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (g_caps[task][s].used) continue;

        g_seq++;
        if (g_seq > SEQ_MAX) g_seq = 1;

        unsigned long h = (g_seq * CAP_MAX_CAPS + (unsigned long)s) * CAP_MAX_TASKS
                          + (unsigned long)task;

        g_caps[task][s].used = 1;
        g_caps[task][s].blob = blob;
        g_caps[task][s].rights = rights;
        g_caps[task][s].handle = (int)h;
        g_caps[task][s].parent_task = parent_task;
        g_caps[task][s].parent_slot = parent_slot;
        return (int)h;
    }
    return -CAP_ENOSPC;
}

/* Map (task, handle) to a live slot index, or a negative -CAP_EINVAL. */
static int resolve(int task, int handle) {
    if (task < 0 || task >= CAP_MAX_TASKS) return -CAP_EINVAL;
    if (handle < 0) return -CAP_EINVAL;

    unsigned long h = (unsigned long)handle;
    int htask = (int)(h % (unsigned long)CAP_MAX_TASKS);
    unsigned long rest = h / (unsigned long)CAP_MAX_TASKS;
    int hslot = (int)(rest % (unsigned long)CAP_MAX_CAPS);

    if (htask != task) return -CAP_EINVAL; /* token belongs to another task */

    struct cap_slot *c = &g_caps[task][hslot];
    if (!c->used || c->handle != handle) return -CAP_EINVAL; /* stale token */

    return hslot;
}

int cap_blob_create(int task, unsigned long bytes) {
    if (task < 0 || task >= CAP_MAX_TASKS || !g_task_used[task]) return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES) return -1;

    int b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!g_blobs[i].used) {
            b = i;
            break;
        }
    }
    if (b < 0) return -1;

    int free_slot = 0;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_caps[task][s].used) {
            free_slot = 1;
            break;
        }
    }
    if (!free_slot) return -1;

    g_blobs[b].used = 1;
    g_blobs[b].owner = task;
    g_blobs[b].size = bytes;
    memset(g_blobs[b].data, 0, sizeof g_blobs[b].data);

    return cap_install(task, b, CAP_READ | CAP_WRITE | CAP_GRANT, -1, -1);
}

int cap_blob_destroy(int task, int handle) {
    int s = resolve(task, handle);
    if (s < 0) return s;

    int b = g_caps[task][s].blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !g_blobs[b].used) return -CAP_EINVAL;
    if (g_blobs[b].owner != task) return -CAP_EPERM;

    g_blobs[b].used = 0;
    g_blobs[b].size = 0;
    memset(g_blobs[b].data, 0, sizeof g_blobs[b].data);

    /* Invalidate every capability on this blob, in every task. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int i = 0; i < CAP_MAX_CAPS; i++) {
            if (g_caps[t][i].used && g_caps[t][i].blob == b) slot_free(t, i);
        }
    }
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    int s = resolve(task, handle);
    if (s < 0) return (unsigned long)-1;
    int b = g_caps[task][s].blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !g_blobs[b].used) return (unsigned long)-1;
    return g_blobs[b].size;
}

int cap_rights(int task, int handle) {
    int s = resolve(task, handle);
    if (s < 0) return -1;
    return g_caps[task][s].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len) {
    int s = resolve(task, handle);
    if (s < 0) return s;
    if (!(g_caps[task][s].rights & CAP_READ)) return -CAP_EPERM;

    int b = g_caps[task][s].blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !g_blobs[b].used) return -CAP_EINVAL;

    unsigned long size = g_blobs[b].size;
    if (off > size) return -CAP_EFAULT;
    if (len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0; /* transfers nothing, pointer not examined */
    if (dst == NULL) return -CAP_EFAULT;

    memcpy(dst, g_blobs[b].data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len) {
    int s = resolve(task, handle);
    if (s < 0) return s;
    if (!(g_caps[task][s].rights & CAP_WRITE)) return -CAP_EPERM;

    int b = g_caps[task][s].blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !g_blobs[b].used) return -CAP_EINVAL;

    unsigned long size = g_blobs[b].size;
    if (off > size) return -CAP_EFAULT;
    if (len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (src == NULL) return -CAP_EFAULT;

    memcpy(g_blobs[b].data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights) {
    int s = resolve(task, handle);
    if (s < 0) return s;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !g_task_used[to_task]) return -CAP_EINVAL;

    int held = g_caps[task][s].rights;
    if (!(held & CAP_GRANT)) return -CAP_EPERM;
    if (rights == 0 || (rights & ~held) != 0) return -CAP_EINVAL;

    return cap_install(to_task, g_caps[task][s].blob, rights, task, s);
}

/* Is (t, s) a transitive child of (target_task, target_slot)? */
static int is_descendant(int t, int s, int target_task, int target_slot) {
    int pt = g_caps[t][s].parent_task;
    int ps = g_caps[t][s].parent_slot;

    while (pt >= 0) {
        if (pt >= CAP_MAX_TASKS || ps < 0 || ps >= CAP_MAX_CAPS) return 0;
        if (!g_caps[pt][ps].used) return 0; /* defensive: broken lineage ends here */
        if (pt == target_task && ps == target_slot) return 1;
        int npt = g_caps[pt][ps].parent_task;
        int nps = g_caps[pt][ps].parent_slot;
        pt = npt;
        ps = nps;
    }
    return 0;
}

int cap_revoke(int task, int handle) {
    int s = resolve(task, handle);
    if (s < 0) return s;

    int doomed[CAP_MAX_TASKS][CAP_MAX_CAPS];
    memset(doomed, 0, sizeof doomed);

    /* Mark first, free afterwards: the ancestor chains stay intact while marking. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int i = 0; i < CAP_MAX_CAPS; i++) {
            if (!g_caps[t][i].used) continue;
            if (t == task && i == s) continue; /* the given capability survives */
            if (is_descendant(t, i, task, s)) doomed[t][i] = 1;
        }
    }

    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int i = 0; i < CAP_MAX_CAPS; i++) {
            if (doomed[t][i]) slot_free(t, i);
        }
    }
    return 0;
}
