#include "capability.h"

#include <string.h>

/*
 * Fixed-table implementation of the capability-based object manager.
 *
 * Handles are opaque tokens, not raw indices. A handle encodes the owning
 * task id, the capability slot, and a per-slot serial number:
 *
 *     handle = (serial * CAP_MAX_TASKS + task) << 3 | slot
 *
 * The task id is baked into the token, so a handle obtained by one task is
 * never valid for another task (decoded task id mismatches -> -CAP_EINVAL),
 * even if that other task happens to hold a capability in the same slot.
 * The serial number is bumped every time a slot is (re)installed, so an
 * invalidated or revoked handle can never become usable again when its slot
 * (or its blob's slot) is reused by a later create.
 *
 * Every capability records its parent (task, slot, serial), forming a
 * derivation tree rooted at the capability installed by cap_blob_create
 * (which has no parent). cap_revoke walks this tree and invalidates every
 * descendant, in every task's table; the revoked capability itself survives.
 */

typedef struct {
    int valid; /* task id in use */
} cap_task;

typedef struct {
    int used;
    int owner;
    unsigned long size;
    unsigned long gen; /* bumped every time the slot is reused */
    unsigned char data[CAP_BLOB_BYTES];
} cap_blob;

typedef struct {
    int valid;
    int blob;
    unsigned long blob_gen;
    int rights;
    int parent_task;   /* -1 for blob-created capabilities */
    int parent_slot;   /* -1 for blob-created capabilities */
    unsigned long parent_serial;
    unsigned long serial; /* bumped every time the slot is reinstalled */
} cap_entry;

static cap_task g_tasks[CAP_MAX_TASKS];
static cap_blob g_blobs[CAP_MAX_BLOBS];
static cap_entry g_caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static unsigned long g_next_serial[CAP_MAX_TASKS][CAP_MAX_CAPS];

#define SLOT_BITS 3 /* CAP_MAX_CAPS == 8, a power of two */

static int make_handle(int task, int slot, unsigned long serial)
{
    unsigned long h = serial * (unsigned long)CAP_MAX_TASKS + (unsigned long)task;
    h = (h << SLOT_BITS) | (unsigned long)slot;
    return (int)h;
}

/* Returns 1 and stores the slot if (task, handle) names a live capability. */
static int find_cap(int task, int handle, int *slot_out)
{
    if (handle < 0 || task < 0 || task >= CAP_MAX_TASKS || !g_tasks[task].valid)
        return 0;
    unsigned long h = (unsigned long)handle;
    int slot = (int)(h & (unsigned long)(CAP_MAX_CAPS - 1));
    if (slot >= CAP_MAX_CAPS)
        return 0;
    unsigned long rest = h >> SLOT_BITS;
    if (rest % (unsigned long)CAP_MAX_TASKS != (unsigned long)task)
        return 0;
    unsigned long serial = rest / (unsigned long)CAP_MAX_TASKS;
    cap_entry *e = &g_caps[task][slot];
    if (!e->valid || e->serial != serial)
        return 0;
    if (!g_blobs[e->blob].used || g_blobs[e->blob].gen != e->blob_gen)
        return 0;
    *slot_out = slot;
    return 1;
}

int cap_init(void)
{
    memset(g_tasks, 0, sizeof g_tasks);
    memset(g_blobs, 0, sizeof g_blobs);
    memset(g_caps, 0, sizeof g_caps);
    memset(g_next_serial, 0, sizeof g_next_serial);
    return 0;
}

int cap_task_create(void)
{
    int i;
    for (i = 0; i < CAP_MAX_TASKS; i++)
        if (!g_tasks[i].valid) {
            g_tasks[i].valid = 1;
            return i;
        }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b, s;

    if (task < 0 || task >= CAP_MAX_TASKS || !g_tasks[task].valid)
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    b = -1;
    for (s = 0; s < CAP_MAX_BLOBS; s++)
        if (!g_blobs[s].used) {
            b = s;
            break;
        }
    if (b < 0)
        return -1;

    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (!g_caps[task][s].valid)
            break;
    if (s >= CAP_MAX_CAPS)
        return -1;

    g_blobs[b].used = 1;
    g_blobs[b].owner = task;
    g_blobs[b].size = bytes;
    g_blobs[b].gen++;

    g_caps[task][s].valid = 1;
    g_caps[task][s].blob = b;
    g_caps[task][s].blob_gen = g_blobs[b].gen;
    g_caps[task][s].rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    g_caps[task][s].parent_task = -1;
    g_caps[task][s].parent_slot = -1;
    g_caps[task][s].parent_serial = 0;
    g_caps[task][s].serial = g_next_serial[task][s]++;

    return make_handle(task, s, g_caps[task][s].serial);
}

int cap_blob_destroy(int task, int handle)
{
    int slot, t, s;
    int b;

    if (!find_cap(task, handle, &slot))
        return -CAP_EINVAL;
    b = g_caps[task][slot].blob;
    if (g_blobs[b].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on the blob, in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (s = 0; s < CAP_MAX_CAPS; s++)
            if (g_caps[t][s].valid && g_caps[t][s].blob == b)
                g_caps[t][s].valid = 0;

    g_blobs[b].used = 0;
    g_blobs[b].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int slot;

    if (!find_cap(task, handle, &slot))
        return (unsigned long)-1;
    return g_blobs[g_caps[task][slot].blob].size;
}

int cap_rights(int task, int handle)
{
    int slot;

    if (!find_cap(task, handle, &slot))
        return -1;
    return g_caps[task][slot].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    int slot;
    cap_entry *e;
    cap_blob *bl;

    if (!find_cap(task, handle, &slot))
        return -CAP_EINVAL;
    e = &g_caps[task][slot];
    if (!(e->rights & CAP_READ))
        return -CAP_EPERM;
    bl = &g_blobs[e->blob];
    if (off > bl->size || len > bl->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;
    memcpy(dst, bl->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    int slot;
    cap_entry *e;
    cap_blob *bl;

    if (!find_cap(task, handle, &slot))
        return -CAP_EINVAL;
    e = &g_caps[task][slot];
    if (!(e->rights & CAP_WRITE))
        return -CAP_EPERM;
    bl = &g_blobs[e->blob];
    if (off > bl->size || len > bl->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;
    memcpy(bl->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int slot, s;
    cap_entry *e, *n;
    const int all_rights = CAP_READ | CAP_WRITE | CAP_GRANT;

    if (!find_cap(task, handle, &slot))
        return -CAP_EINVAL;
    e = &g_caps[task][slot];
    if (!(e->rights & CAP_GRANT))
        return -CAP_EPERM;
    if (rights == 0 || (rights & ~all_rights) != 0)
        return -CAP_EINVAL;
    if ((rights & ~e->rights) != 0)
        return -CAP_EPERM;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !g_tasks[to_task].valid)
        return -CAP_EINVAL;

    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (!g_caps[to_task][s].valid)
            break;
    if (s >= CAP_MAX_CAPS)
        return -CAP_ENOSPC;

    n = &g_caps[to_task][s];
    n->valid = 1;
    n->blob = e->blob;
    n->blob_gen = e->blob_gen;
    n->rights = rights;
    n->parent_task = task;
    n->parent_slot = slot;
    n->parent_serial = e->serial;
    n->serial = g_next_serial[to_task][s]++;

    return make_handle(to_task, s, n->serial);
}

/* Walk the parent chain: is e derived (directly or transitively) from the
 * capability (task, slot, serial)? Parent chains are acyclic because a grant
 * always names a capability that already exists. The chain may only be walked
 * while every entry on it is still live, so callers must collect the whole
 * descendant set before invalidating any of it. */
static int is_descendant(cap_entry *e, int task, int slot, unsigned long serial)
{
    int t = e->parent_task, s = e->parent_slot;
    unsigned long ser = e->parent_serial;

    while (s >= 0) {
        if (t == task && s == slot && ser == serial)
            return 1;
        /* Parent entry must still name the same capability, else the chain
         * is broken (it can only break after both this entry and its parent
         * were already invalidated together). */
        {
            cap_entry *p = &g_caps[t][s];
            if (!p->valid || p->serial != ser)
                return 0;
            t = p->parent_task;
            s = p->parent_slot;
            ser = p->parent_serial;
        }
    }
    return 0;
}

int cap_revoke(int task, int handle)
{
    int slot, t, s;
    unsigned long serial;
    unsigned char doomed[CAP_MAX_TASKS][CAP_MAX_CAPS];

    if (!find_cap(task, handle, &slot))
        return -CAP_EINVAL;
    serial = g_caps[task][slot].serial;

    /*
     * Two phases. A descendant is found by walking its parent chain, which is
     * only possible while each link is live, so first mark the whole
     * descendant set and only then invalidate it. Invalidating during the
     * walk would break every chain that passes through an already-visited
     * entry, leaving deeper descendants alive depending on table order.
     */
    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (s = 0; s < CAP_MAX_CAPS; s++)
            doomed[t][s] = (unsigned char)(g_caps[t][s].valid &&
                                           is_descendant(&g_caps[t][s], task, slot, serial));

    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (s = 0; s < CAP_MAX_CAPS; s++)
            if (doomed[t][s])
                g_caps[t][s].valid = 0;
    return 0;
}
