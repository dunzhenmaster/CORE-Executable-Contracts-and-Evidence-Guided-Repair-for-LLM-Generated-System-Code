#include <string.h>

#include "capability.h"

/*
 * Capability-based object manager.
 *
 * All bookkeeping lives in fixed static tables; no allocation, threads,
 * signals or atomics are used.
 *
 * A handle is an opaque token, not a raw index. It encodes the owning task,
 * the capability slot and a per-slot generation:
 *
 *     handle = (task << 28) | (generation << 3) | slot
 *
 * A handle is therefore only ever valid for the task that received it, and
 * once a slot is freed its generation advances, so the old token can never
 * be revived even when the slot or the blob slot is reused.
 *
 * Each capability also carries a globally unique uid and the uid of the
 * capability it was derived from, which makes transitive revocation
 * straightforward.
 */

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define CAP_GEN_BITS   25
#define CAP_GEN_MASK   ((1 << CAP_GEN_BITS) - 1)
#define CAP_SLOT_MASK  (CAP_MAX_CAPS - 1)

struct cap {
    int in_use;
    int generation;
    int blob;        /* index into the blob table */
    int rights;      /* CAP_* bitmask */
    int uid;         /* globally unique capability id */
    int parent_uid;  /* uid this capability was derived from, 0 = root */
};

struct task {
    int in_use;
    struct cap caps[CAP_MAX_CAPS];
};

struct blob {
    int in_use;
    int owner;       /* owning task id */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct task g_tasks[CAP_MAX_TASKS];
static struct blob g_blobs[CAP_MAX_BLOBS];
static int g_next_uid;

static int encode_handle(int task, int slot, int generation)
{
    return (task << 28) | ((generation & CAP_GEN_MASK) << 3) |
           (slot & CAP_SLOT_MASK);
}

/* Resolve a task-local opaque handle. NULL means a bad handle. */
static struct cap *resolve_cap(int task, int handle)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !g_tasks[task].in_use)
        return NULL;
    if (handle < 0)
        return NULL;

    int encoded_task = (handle >> 28) & 0x7;
    int slot = handle & CAP_SLOT_MASK;
    int generation = (handle >> 3) & CAP_GEN_MASK;

    if (encoded_task != task)
        return NULL;
    if (slot < 0 || slot >= CAP_MAX_CAPS)
        return NULL;

    struct cap *c = &g_tasks[task].caps[slot];
    if (!c->in_use || c->generation != generation)
        return NULL;
    return c;
}

static void release_cap(int task, int slot)
{
    struct cap *c = &g_tasks[task].caps[slot];
    c->in_use = 0;
    c->blob = -1;
    c->rights = 0;
    c->uid = 0;
    c->parent_uid = 0;
    /* Advance the generation so the old handle stays dead forever. */
    c->generation = (c->generation + 1) & CAP_GEN_MASK;
}

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_tasks[task].in_use;
}

int cap_init(void)
{
    memset(g_tasks, 0, sizeof(g_tasks));
    memset(g_blobs, 0, sizeof(g_blobs));
    g_next_uid = 1;
    return 0;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].in_use) {
            g_tasks[t].in_use = 1;
            memset(g_tasks[t].caps, 0, sizeof(g_tasks[t].caps));
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (!task_valid(task))
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    /* Validate every resource before committing anything. */
    int blob_slot = -1;
    for (int b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!g_blobs[b].in_use) {
            blob_slot = b;
            break;
        }
    }
    if (blob_slot < 0)
        return -1;

    int cap_slot = -1;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_tasks[task].caps[s].in_use) {
            cap_slot = s;
            break;
        }
    }
    if (cap_slot < 0)
        return -1;

    struct blob *b = &g_blobs[blob_slot];
    b->in_use = 1;
    b->owner = task;
    b->size = bytes;
    /* Initial byte content is unspecified by the contract. */

    struct cap *c = &g_tasks[task].caps[cap_slot];
    c->in_use = 1;
    c->blob = blob_slot;
    c->rights = CAP_ALL_RIGHTS;
    c->uid = g_next_uid++;
    c->parent_uid = 0;

    return encode_handle(task, cap_slot, c->generation);
}

int cap_blob_destroy(int task, int handle)
{
    struct cap *c = resolve_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;

    int blob_slot = c->blob;
    if (g_blobs[blob_slot].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob in every task. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].in_use)
            continue;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap *other = &g_tasks[t].caps[s];
            if (other->in_use && other->blob == blob_slot)
                release_cap(t, s);
        }
    }

    g_blobs[blob_slot].in_use = 0;
    g_blobs[blob_slot].owner = -1;
    g_blobs[blob_slot].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct cap *c = resolve_cap(task, handle);
    if (c == NULL)
        return (unsigned long)-1;
    return g_blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    struct cap *c = resolve_cap(task, handle);
    if (c == NULL)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    struct cap *c = resolve_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    unsigned long size = g_blobs[c->blob].size;
    /* Range check first; it applies even to zero-length transfers. */
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, g_blobs[c->blob].data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    struct cap *c = resolve_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    unsigned long size = g_blobs[c->blob].size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(g_blobs[c->blob].data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct cap *src = resolve_cap(task, handle);
    if (src == NULL)
        return -CAP_EINVAL;
    if (!task_valid(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS))
        return -CAP_EINVAL;
    if (!(src->rights & CAP_GRANT) || (rights & ~src->rights))
        return -CAP_EPERM;

    int slot = -1;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_tasks[to_task].caps[s].in_use) {
            slot = s;
            break;
        }
    }
    if (slot < 0)
        return -CAP_ENOSPC;

    struct cap *dst = &g_tasks[to_task].caps[slot];
    dst->in_use = 1;
    dst->blob = src->blob;
    dst->rights = rights;
    dst->uid = g_next_uid++;
    dst->parent_uid = src->uid;

    return encode_handle(to_task, slot, dst->generation);
}

int cap_revoke(int task, int handle)
{
    struct cap *root = resolve_cap(task, handle);
    if (root == NULL)
        return -CAP_EINVAL;

    int target_uid = root->uid;

    /* Collect the transitive closure of descendant uids. */
    int set[CAP_MAX_TASKS * CAP_MAX_CAPS + 1];
    int count = 0;
    set[count++] = target_uid;

    int grew = 1;
    while (grew) {
        grew = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            if (!g_tasks[t].in_use)
                continue;
            for (int s = 0; s < CAP_MAX_CAPS; s++) {
                struct cap *c = &g_tasks[t].caps[s];
                if (!c->in_use || c->uid == target_uid)
                    continue;
                int already = 0;
                for (int i = 0; i < count; i++) {
                    if (set[i] == c->uid) {
                        already = 1;
                        break;
                    }
                }
                if (already)
                    continue;
                int parent_known = 0;
                for (int i = 0; i < count; i++) {
                    if (set[i] == c->parent_uid) {
                        parent_known = 1;
                        break;
                    }
                }
                if (parent_known) {
                    set[count++] = c->uid;
                    grew = 1;
                }
            }
        }
    }

    /* Free every descendant; the capability named by the call survives. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].in_use)
            continue;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap *c = &g_tasks[t].caps[s];
            if (!c->in_use || c->uid == target_uid)
                continue;
            for (int i = 0; i < count; i++) {
                if (set[i] == c->uid) {
                    release_cap(t, s);
                    break;
                }
            }
        }
    }

    return 0;
}
