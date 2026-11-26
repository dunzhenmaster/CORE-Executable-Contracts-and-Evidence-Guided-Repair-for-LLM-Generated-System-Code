#include "capability.h"

/*
 * Capability-based object manager.
 *
 * Handles are opaque tokens: handle = (generation << 6) | slot_index.
 * A slot's generation is bumped every time the slot is (re)used, so a
 * handle that has been invalidated by revoke or blob destruction stays
 * invalid forever, even if the slot is later reused. Stale handle values
 * simply never match the current generation -> -CAP_EINVAL.
 */

#define CAP_NUM_CAPS (CAP_MAX_TASKS * CAP_MAX_CAPS)

typedef struct {
    int      in_use;
    int      task;       /* task whose table holds this capability */
    int      blob;       /* blob slot this capability designates */
    int      rights;
    int      parent;     /* slot index of the capability this one was derived from, or -1 */
    unsigned long gen;   /* current generation of this slot */
} cap_rec_t;

typedef struct {
    int       in_use;
    int       owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_t;

static int      g_task_used[CAP_MAX_TASKS];
static blob_t   g_blobs[CAP_MAX_BLOBS];
static cap_rec_t g_caps[CAP_NUM_CAPS];

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

static int valid_task(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_task_used[task];
}

/* Map a handle to a live slot index, or -1. */
static int handle_slot(int handle)
{
    int idx;
    unsigned long gen;

    if (handle < 0)
        return -1;
    idx = (int)(handle & 63);
    gen = (unsigned long)handle >> 6;
    if (idx >= CAP_NUM_CAPS || gen == 0)
        return -1;
    if (!g_caps[idx].in_use || g_caps[idx].gen != gen)
        return -1;
    return idx;
}

/* Allocate a slot for `task`, bumping its generation. Returns slot or -1. */
static int alloc_slot(int task)
{
    for (int i = 0; i < CAP_NUM_CAPS; i++) {
        if (!g_caps[i].in_use) {
            g_caps[i].in_use = 1;
            g_caps[i].task   = task;
            g_caps[i].blob   = -1;
            g_caps[i].rights = 0;
            g_caps[i].parent = -1;
            g_caps[i].gen++;   /* stale handles from earlier use stay dead */
            return i;
        }
    }
    return -1;
}

static int handle_of(int slot)
{
    return (int)((g_caps[slot].gen << 6) | (unsigned long)slot);
}

/* Count live capabilities held by `task`. */
static int count_task_caps(int task)
{
    int n = 0;
    for (int i = 0; i < CAP_NUM_CAPS; i++)
        if (g_caps[i].in_use && g_caps[i].task == task)
            n++;
    return n;
}

/* Is `anc` an ancestor of (or equal to) slot `s`? */
static int is_derived_from(int s, int anc)
{
    for (int cur = s; cur >= 0; cur = g_caps[cur].parent)
        if (cur == anc)
            return 1;
    return 0;
}

int cap_init(void)
{
    for (int i = 0; i < CAP_MAX_TASKS; i++)
        g_task_used[i] = 0;
    for (int i = 0; i < CAP_MAX_BLOBS; i++)
        g_blobs[i].in_use = 0;
    for (int i = 0; i < CAP_NUM_CAPS; i++) {
        g_caps[i].in_use = 0;
        g_caps[i].blob   = -1;
        g_caps[i].parent = -1;
        g_caps[i].gen    = 0;
    }
    return 0;
}

int cap_task_create(void)
{
    for (int i = 0; i < CAP_MAX_TASKS; i++) {
        if (!g_task_used[i]) {
            g_task_used[i] = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int bslot, cslot;

    if (!valid_task(task) || bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;
    if (count_task_caps(task) >= CAP_MAX_CAPS)
        return -1;

    bslot = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!g_blobs[i].in_use) {
            bslot = i;
            break;
        }
    }
    if (bslot < 0)
        return -1;

    cslot = alloc_slot(task);
    if (cslot < 0)
        return -1;   /* impossible here (counts checked), but keep no partial state */

    g_blobs[bslot].in_use = 1;
    g_blobs[bslot].owner  = task;
    g_blobs[bslot].size   = bytes;

    g_caps[cslot].blob   = bslot;
    g_caps[cslot].rights = CAP_ALL_RIGHTS;
    g_caps[cslot].parent = -1;

    return handle_of(cslot);
}

int cap_blob_destroy(int task, int handle)
{
    int slot = handle_slot(handle);
    int bslot;

    if (slot < 0)
        return -CAP_EINVAL;
    bslot = g_caps[slot].blob;
    if (g_blobs[bslot].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob in every task. */
    for (int i = 0; i < CAP_NUM_CAPS; i++)
        if (g_caps[i].in_use && g_caps[i].blob == bslot)
            g_caps[i].in_use = 0;

    g_blobs[bslot].in_use = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int slot = handle_slot(handle);
    if (slot < 0 || !valid_task(task) || g_caps[slot].task != task)
        return (unsigned long)-1;
    return g_blobs[g_caps[slot].blob].size;
}

int cap_rights(int task, int handle)
{
    int slot = handle_slot(handle);
    if (slot < 0 || !valid_task(task) || g_caps[slot].task != task)
        return -1;
    return g_caps[slot].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    int slot = handle_slot(handle);
    int bslot;
    unsigned long size;

    if (slot < 0 || !valid_task(task) || g_caps[slot].task != task)
        return -CAP_EINVAL;
    if (!(g_caps[slot].rights & CAP_READ))
        return -CAP_EPERM;

    bslot = g_caps[slot].blob;
    size  = g_blobs[bslot].size;

    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == 0)
        return -CAP_EFAULT;

    for (unsigned long i = 0; i < len; i++)
        ((unsigned char *)dst)[i] = g_blobs[bslot].data[off + i];
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    int slot = handle_slot(handle);
    int bslot;
    unsigned long size;

    if (slot < 0 || !valid_task(task) || g_caps[slot].task != task)
        return -CAP_EINVAL;
    if (!(g_caps[slot].rights & CAP_WRITE))
        return -CAP_EPERM;

    bslot = g_caps[slot].blob;
    size  = g_blobs[bslot].size;

    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == 0)
        return -CAP_EFAULT;

    for (unsigned long i = 0; i < len; i++)
        g_blobs[bslot].data[off + i] = ((const unsigned char *)src)[i];
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int slot = handle_slot(handle);
    int cslot;

    if (slot < 0 || !valid_task(task) || g_caps[slot].task != task)
        return -CAP_EINVAL;
    if (!valid_task(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(g_caps[slot].rights & CAP_GRANT) || (rights & ~g_caps[slot].rights) != 0)
        return -CAP_EPERM;
    if (count_task_caps(to_task) >= CAP_MAX_CAPS)
        return -CAP_ENOSPC;

    cslot = alloc_slot(to_task);
    if (cslot < 0)
        return -CAP_ENOSPC;   /* no partial state: nothing installed yet */

    g_caps[cslot].blob   = g_caps[slot].blob;
    g_caps[cslot].rights = rights;
    g_caps[cslot].parent = slot;

    return handle_of(cslot);
}

int cap_revoke(int task, int handle)
{
    int slot = handle_slot(handle);

    if (slot < 0 || !valid_task(task) || g_caps[slot].task != task)
        return -CAP_EINVAL;

    /* Every live capability derived (transitively) from this one dies;
     * the capability itself survives. */
    for (int i = 0; i < CAP_NUM_CAPS; i++)
        if (g_caps[i].in_use && i != slot && is_derived_from(i, slot))
            g_caps[i].in_use = 0;

    return 0;
}
