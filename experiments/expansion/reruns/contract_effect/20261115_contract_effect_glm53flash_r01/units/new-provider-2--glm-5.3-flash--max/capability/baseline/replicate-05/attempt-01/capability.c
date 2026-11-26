#include "capability.h"

#include <string.h>

/*
 * Capability-based object manager.
 *
 * Design notes
 * ------------
 * All state lives in one fixed-size static table below: no heap, no threads,
 * no signals.
 *
 * Handles are unique serial numbers ("tokens, not raw indices").  Every
 * capability ever installed gets a fresh serial from a monotonically
 * increasing counter, and a handle is validated by searching the *calling*
 * task's capability table for that serial.  Consequences:
 *
 *  - A handle from task A used with task B is simply not found in B's table:
 *    -CAP_EINVAL, even if both tasks hold capabilities in the same slot.
 *  - When a capability is revoked, or a blob is destroyed, its serial is gone
 *    for good; the serial counter never reissues it, so those handle values
 *    stay unusable even after blob slots (or cap slots) are reused.
 *
 * Derivation: each granted capability records the serial of the capability it
 * was derived from (0 for the creator's root capability).  cap_revoke() kills
 * every live capability whose parent is the revoked one, repeatedly, until a
 * fixpoint - that covers transitive (grant-of-a-grant) revocation across all
 * tasks.  The invariant "every live capability's parent is live" holds because
 * capabilities are only removed by this same transitive sweep or by blob
 * destruction (which removes all capabilities on the blob anyway).
 */

struct cap_slot {
    int used;
    unsigned long serial; /* the handle; unique forever */
    int blob;             /* index into the blob table */
    int rights;           /* CAP_READ | CAP_WRITE | CAP_GRANT */
    unsigned long parent; /* serial of the capability this derives from, 0 = root */
};

struct blob_slot {
    int used;
    int owner; /* task id of the creating task */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

struct task_slot {
    int used;
    struct cap_slot caps[CAP_MAX_CAPS];
};

static struct {
    struct task_slot tasks[CAP_MAX_TASKS];
    struct blob_slot blobs[CAP_MAX_BLOBS];
    unsigned long next_serial; /* last serial handed out; ++next_serial starts at 1 */
} cap_state;

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

static int task_ok(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && cap_state.tasks[task].used;
}

/* Look up a live capability by handle in one task's own table. */
static struct cap_slot *find_cap(int task, int handle)
{
    if (!task_ok(task) || handle <= 0)
        return NULL;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        struct cap_slot *c = &cap_state.tasks[task].caps[i];
        if (c->used && c->serial == (unsigned long)handle)
            return c;
    }
    return NULL;
}

/* Look up a live capability by serial across every task (revocation helper). */
static struct cap_slot *find_live_serial(unsigned long serial)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!cap_state.tasks[t].used)
            continue;
        for (int i = 0; i < CAP_MAX_CAPS; i++) {
            struct cap_slot *c = &cap_state.tasks[t].caps[i];
            if (c->used && c->serial == serial)
                return c;
        }
    }
    return NULL;
}

static void clear_cap(struct cap_slot *c)
{
    c->used = 0;
    c->serial = 0;
    c->blob = 0;
    c->rights = 0;
    c->parent = 0;
}

int cap_init(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        cap_state.tasks[t].used = 0;
        for (int i = 0; i < CAP_MAX_CAPS; i++)
            clear_cap(&cap_state.tasks[t].caps[i]);
    }
    for (int b = 0; b < CAP_MAX_BLOBS; b++) {
        cap_state.blobs[b].used = 0;
        cap_state.blobs[b].owner = 0;
        cap_state.blobs[b].size = 0;
    }
    cap_state.next_serial = 0;
    return 0;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!cap_state.tasks[t].used) {
            cap_state.tasks[t].used = 1;
            for (int i = 0; i < CAP_MAX_CAPS; i++)
                clear_cap(&cap_state.tasks[t].caps[i]);
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (!task_ok(task))
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    int b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!cap_state.blobs[i].used) {
            b = i;
            break;
        }
    }
    if (b < 0)
        return -1; /* no free blob slot */

    int slot = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!cap_state.tasks[task].caps[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -1; /* no free capability slot in the owner's table */

    struct blob_slot *bl = &cap_state.blobs[b];
    bl->used = 1;
    bl->owner = task;
    bl->size = bytes;
    memset(bl->data, 0, sizeof(bl->data)); /* initial contents are unspecified */

    struct cap_slot *c = &cap_state.tasks[task].caps[slot];
    c->used = 1;
    c->serial = ++cap_state.next_serial;
    c->blob = b;
    c->rights = CAP_ALL_RIGHTS;
    c->parent = 0;
    return (int)c->serial;
}

int cap_blob_destroy(int task, int handle)
{
    struct cap_slot *c = find_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (!cap_state.blobs[c->blob].used)
        return -CAP_EINVAL;
    if (cap_state.blobs[c->blob].owner != task)
        return -CAP_EPERM;

    int b = c->blob;
    /* Invalidate every capability on this blob, in every task.  Their serials
     * are never reissued, so those handle values stay bad forever. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!cap_state.tasks[t].used)
            continue;
        for (int i = 0; i < CAP_MAX_CAPS; i++) {
            struct cap_slot *k = &cap_state.tasks[t].caps[i];
            if (k->used && k->blob == b)
                clear_cap(k);
        }
    }
    cap_state.blobs[b].used = 0;
    cap_state.blobs[b].owner = 0;
    cap_state.blobs[b].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct cap_slot *c = find_cap(task, handle);
    if (!c || !cap_state.blobs[c->blob].used)
        return (unsigned long)-1;
    return cap_state.blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    struct cap_slot *c = find_cap(task, handle);
    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    struct cap_slot *c = find_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    struct blob_slot *bl = &cap_state.blobs[c->blob];
    if (!bl->used)
        return -CAP_EINVAL;

    if (off > bl->size)
        return -CAP_EFAULT;
    if (len == 0)
        return 0; /* transfers nothing, pointer not examined */
    if (len > bl->size - off)
        return -CAP_EFAULT; /* overflow-safe form of off + len > size */

    memcpy(dst, bl->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    struct cap_slot *c = find_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    struct blob_slot *bl = &cap_state.blobs[c->blob];
    if (!bl->used)
        return -CAP_EINVAL;

    if (off > bl->size)
        return -CAP_EFAULT;
    if (len == 0)
        return 0; /* transfers nothing, pointer not examined */
    if (len > bl->size - off)
        return -CAP_EFAULT; /* checked before any byte is written */

    memcpy(bl->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct cap_slot *c = find_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;

    /* An empty request, or one naming undefined bits, is a bad argument. */
    if (rights == 0 || (rights & ~(unsigned)CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!task_ok(to_task))
        return -CAP_EINVAL;

    /* Authority: the caller must hold CAP_GRANT, and may not confer rights it
     * does not hold itself. */
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~(unsigned)c->rights) != 0)
        return -CAP_EPERM;

    int slot = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!cap_state.tasks[to_task].caps[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -CAP_ENOSPC;

    struct cap_slot *n = &cap_state.tasks[to_task].caps[slot];
    n->used = 1;
    n->serial = ++cap_state.next_serial;
    n->blob = c->blob;
    n->rights = rights;
    n->parent = c->serial;
    return (int)n->serial;
}

int cap_revoke(int task, int handle)
{
    struct cap_slot *c = find_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;

    unsigned long root = c->serial;
    /* Kill every capability derived from root, directly or transitively, in
     * every task; root itself survives.  Repeat until a fixpoint so grants of
     * grants die too. */
    for (int changed = 1; changed;) {
        changed = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            if (!cap_state.tasks[t].used)
                continue;
            for (int i = 0; i < CAP_MAX_CAPS; i++) {
                struct cap_slot *k = &cap_state.tasks[t].caps[i];
                if (!k->used)
                    continue;
                int dead = 0;
                if (k->parent == root)
                    dead = 1;
                else if (k->parent != 0 && find_live_serial(k->parent) == NULL)
                    dead = 1; /* its parent was revoked in this sweep */
                if (dead) {
                    clear_cap(k);
                    changed = 1;
                }
            }
        }
    }
    return 0;
}
