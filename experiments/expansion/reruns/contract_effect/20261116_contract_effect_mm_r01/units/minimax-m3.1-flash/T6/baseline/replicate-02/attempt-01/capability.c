#include <string.h>

#include "capability.h"

#define CAP_SLOT_COUNT (CAP_MAX_TASKS * CAP_MAX_CAPS)
#define CAP_PARENT_NONE 0xFFFFFFFFu
#define CAP_GEN_MAX     0x7FFFu

typedef struct {
    int      used;
    int      blob;          /* index into g_blobs */
    int      rights;
    int      owner_task;    /* task whose capability table holds this slot */
    unsigned parent_slot;   /* slot this capability was derived from */
    unsigned parent_gen;
    unsigned gen;           /* generation of the current occupant of the slot */
} cap_slot;

typedef struct {
    int           used;
    int           owner;
    unsigned long size;
    unsigned char bytes[CAP_BLOB_BYTES];
} cap_blob;

static cap_slot g_slots[CAP_SLOT_COUNT];
static cap_blob g_blobs[CAP_MAX_BLOBS];
static int      g_tasks[CAP_MAX_TASKS];

/* ------------------------------------------------------------------ */
/* helpers                                                            */
/* ------------------------------------------------------------------ */

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_tasks[task];
}

static int handle_encode(int slot, unsigned gen)
{
    return (int)(((gen & CAP_GEN_MAX) << 16) | (unsigned)slot);
}

static int cap_resolve(int task, int handle, int *slot_out, unsigned *gen_out)
{
    int slot;
    unsigned gen;

    if (!task_valid(task))
        return CAP_EINVAL;
    if (handle < 0)
        return CAP_EINVAL;

    slot = handle & 0xFFFF;
    gen = ((unsigned)handle >> 16) & CAP_GEN_MAX;
    if (slot >= CAP_SLOT_COUNT)
        return CAP_EINVAL;
    if (!g_slots[slot].used)
        return CAP_EINVAL;
    if (g_slots[slot].gen != gen)
        return CAP_EINVAL;
    if (g_slots[slot].owner_task != task)
        return CAP_EINVAL;

    *slot_out = slot;
    *gen_out = gen;
    return 0;
}

static void slot_release(int slot)
{
    g_slots[slot].used = 0;
    g_slots[slot].blob = -1;
    g_slots[slot].rights = 0;
    g_slots[slot].parent_slot = CAP_PARENT_NONE;
    g_slots[slot].parent_gen = 0;
    g_slots[slot].gen = g_slots[slot].gen % CAP_GEN_MAX + 1;
}

static int slot_alloc(int task, int blob, int rights, unsigned parent_slot,
                      unsigned parent_gen, int *handle_out)
{
    int i, slot;

    for (i = 0; i < CAP_MAX_CAPS; i++) {
        slot = task * CAP_MAX_CAPS + i;
        if (g_slots[slot].used)
            continue;
        g_slots[slot].used = 1;
        g_slots[slot].blob = blob;
        g_slots[slot].rights = rights;
        g_slots[slot].owner_task = task;
        g_slots[slot].parent_slot = parent_slot;
        g_slots[slot].parent_gen = parent_gen;
        *handle_out = handle_encode(slot, g_slots[slot].gen);
        return 0;
    }
    return CAP_ENOSPC;
}

/* True when the capability in `slot` was derived (transitively) from the
 * capability identified by (target_slot, target_gen). */
static int slot_is_derived(int slot, int target_slot, unsigned target_gen)
{
    int cur = slot;

    for (;;) {
        const cap_slot *c = &g_slots[cur];

        if (c->parent_slot == (unsigned)target_slot && c->parent_gen == target_gen)
            return 1;
        if (c->parent_slot >= CAP_SLOT_COUNT)
            return 0;
        if (!g_slots[c->parent_slot].used || g_slots[c->parent_slot].gen != c->parent_gen)
            return 0;
        cur = (int)c->parent_slot;
    }
}

/* ------------------------------------------------------------------ */
/* public interface                                                    */
/* ------------------------------------------------------------------ */

int cap_init(void)
{
    int i;

    for (i = 0; i < CAP_MAX_TASKS; i++)
        g_tasks[i] = 0;
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        g_blobs[i].used = 0;
        g_blobs[i].owner = -1;
        g_blobs[i].size = 0;
        memset(g_blobs[i].bytes, 0, CAP_BLOB_BYTES);
    }
    for (i = 0; i < CAP_SLOT_COUNT; i++) {
        g_slots[i].used = 0;
        g_slots[i].blob = -1;
        g_slots[i].rights = 0;
        g_slots[i].owner_task = -1;
        g_slots[i].parent_slot = CAP_PARENT_NONE;
        g_slots[i].parent_gen = 0;
        g_slots[i].gen = 1;
    }
    return 0;
}

int cap_task_create(void)
{
    int i;

    for (i = 0; i < CAP_MAX_TASKS; i++) {
        if (!g_tasks[i]) {
            g_tasks[i] = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b, handle;

    if (!task_valid(task))
        return -1;
    if (bytes < 1 || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!g_blobs[b].used)
            break;
    }
    if (b == CAP_MAX_BLOBS)
        return -1;

    if (slot_alloc(task, b, CAP_READ | CAP_WRITE | CAP_GRANT, CAP_PARENT_NONE, 0,
                   &handle) != 0)
        return -1;

    g_blobs[b].used = 1;
    g_blobs[b].owner = task;
    g_blobs[b].size = bytes;
    memset(g_blobs[b].bytes, 0, CAP_BLOB_BYTES);
    return handle;
}

int cap_blob_destroy(int task, int handle)
{
    int slot, i, blob;
    unsigned gen;

    if (cap_resolve(task, handle, &slot, &gen) != 0)
        return -CAP_EINVAL;

    blob = g_slots[slot].blob;
    if (g_blobs[blob].owner != task)
        return -CAP_EPERM;

    for (i = 0; i < CAP_SLOT_COUNT; i++) {
        if (g_slots[i].used && g_slots[i].blob == blob)
            slot_release(i);
    }

    g_blobs[blob].used = 0;
    g_blobs[blob].owner = -1;
    g_blobs[blob].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int slot;
    unsigned gen;

    if (cap_resolve(task, handle, &slot, &gen) != 0)
        return (unsigned long)-1;
    return g_blobs[g_slots[slot].blob].size;
}

int cap_rights(int task, int handle)
{
    int slot;
    unsigned gen;

    if (cap_resolve(task, handle, &slot, &gen) != 0)
        return -1;
    return g_slots[slot].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    int slot, blob;
    unsigned gen;
    unsigned long size;

    if (cap_resolve(task, handle, &slot, &gen) != 0)
        return -(long)CAP_EINVAL;
    if (!(g_slots[slot].rights & CAP_READ))
        return -(long)CAP_EPERM;

    blob = g_slots[slot].blob;
    size = g_blobs[blob].size;
    if (off > size || len > size - off)
        return -(long)CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -(long)CAP_EFAULT;

    memcpy(dst, g_blobs[blob].bytes + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    int slot, blob;
    unsigned gen;
    unsigned long size;

    if (cap_resolve(task, handle, &slot, &gen) != 0)
        return -(long)CAP_EINVAL;
    if (!(g_slots[slot].rights & CAP_WRITE))
        return -(long)CAP_EPERM;

    blob = g_slots[slot].blob;
    size = g_blobs[blob].size;
    if (off > size || len > size - off)
        return -(long)CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -(long)CAP_EFAULT;

    memcpy(g_blobs[blob].bytes + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int slot, handle_out;
    unsigned gen;
    const int all = CAP_READ | CAP_WRITE | CAP_GRANT;

    if (cap_resolve(task, handle, &slot, &gen) != 0)
        return -CAP_EINVAL;
    if (!task_valid(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~all) != 0)
        return -CAP_EINVAL;
    if (!(g_slots[slot].rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~g_slots[slot].rights) != 0)
        return -CAP_EPERM;

    if (slot_alloc(to_task, g_slots[slot].blob, rights, (unsigned)slot, gen,
                   &handle_out) != 0)
        return -CAP_ENOSPC;
    return handle_out;
}

int cap_revoke(int task, int handle)
{
    int slot, i;
    unsigned gen;
    int doomed[CAP_SLOT_COUNT];

    if (cap_resolve(task, handle, &slot, &gen) != 0)
        return -CAP_EINVAL;

    for (i = 0; i < CAP_SLOT_COUNT; i++) {
        if (g_slots[i].used && i != slot && slot_is_derived(i, slot, gen))
            doomed[i] = 1;
        else
            doomed[i] = 0;
    }
    for (i = 0; i < CAP_SLOT_COUNT; i++) {
        if (doomed[i])
            slot_release(i);
    }
    return 0;
}
