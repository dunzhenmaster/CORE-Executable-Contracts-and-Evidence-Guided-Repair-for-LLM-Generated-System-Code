#include "capability.h"

#include <string.h>

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

/* A handle packs a globally unique capability id together with the id of the
 * task that owns the capability slot, so a handle can never be replayed
 * against a different task even when that task reuses the same slot index. */
#define CAP_HANDLE_TASK_MASK 7u
#define CAP_HANDLE_UID_SHIFT 3

typedef struct {
    int used;
    int uid;          /* globally unique, never reused */
    int blob;         /* index into g_blobs */
    int parent_uid;   /* uid of the capability this one derives from, -1 if root */
    unsigned rights;
} cap_slot_t;

typedef struct {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_t;

static cap_slot_t g_caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static blob_t g_blobs[CAP_MAX_BLOBS];
static int g_tasks[CAP_MAX_TASKS];
static unsigned g_next_uid = 1;

static int handle_make(int task, unsigned uid)
{
    return (int)((uid << CAP_HANDLE_UID_SHIFT) | ((unsigned)task & CAP_HANDLE_TASK_MASK));
}

/* Resolve a handle for one specific task. Returns NULL for every kind of bad
 * handle: unknown task, malformed handle, handle belonging to another task,
 * handle whose capability was revoked or invalidated, handle whose blob is gone. */
static cap_slot_t *cap_find(int task, int handle)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !g_tasks[task])
        return NULL;
    if (handle < 0)
        return NULL;

    unsigned raw = (unsigned)handle;
    unsigned uid = raw >> CAP_HANDLE_UID_SHIFT;
    int tid = (int)(raw & CAP_HANDLE_TASK_MASK);
    if (tid != task)
        return NULL;

    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        cap_slot_t *slot = &g_caps[task][i];
        if (!slot->used || slot->uid != (int)uid)
            continue;
        if (slot->blob < 0 || slot->blob >= CAP_MAX_BLOBS || !g_blobs[slot->blob].used)
            return NULL;
        return slot;
    }
    return NULL;
}

static void cap_clear(cap_slot_t *slot)
{
    slot->used = 0;
    slot->uid = 0;
    slot->blob = -1;
    slot->parent_uid = -1;
    slot->rights = 0;
}

int cap_init(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        g_tasks[t] = 0;
        for (int i = 0; i < CAP_MAX_CAPS; i++)
            cap_clear(&g_caps[t][i]);
    }
    for (int b = 0; b < CAP_MAX_BLOBS; b++) {
        g_blobs[b].used = 0;
        g_blobs[b].owner = -1;
        g_blobs[b].size = 0;
    }
    /* g_next_uid is deliberately not reset: handle values issued before an
     * init must never become usable again. */
    return 0;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t]) {
            g_tasks[t] = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !g_tasks[task])
        return -1;
    if (bytes == 0 || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    int bslot = -1;
    for (int b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!g_blobs[b].used) {
            bslot = b;
            break;
        }
    }
    if (bslot < 0)
        return -1;

    int cslot = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!g_caps[task][i].used) {
            cslot = i;
            break;
        }
    }
    if (cslot < 0)
        return -1;

    g_blobs[bslot].used = 1;
    g_blobs[bslot].owner = task;
    g_blobs[bslot].size = bytes;
    memset(g_blobs[bslot].data, 0, (size_t)bytes);

    g_caps[task][cslot].used = 1;
    g_caps[task][cslot].uid = (int)g_next_uid++;
    g_caps[task][cslot].blob = bslot;
    g_caps[task][cslot].parent_uid = -1;
    g_caps[task][cslot].rights = CAP_ALL_RIGHTS;

    return handle_make(task, g_next_uid - 1);
}

int cap_blob_destroy(int task, int handle)
{
    cap_slot_t *cap = cap_find(task, handle);
    if (!cap)
        return -CAP_EINVAL;

    int b = cap->blob;
    if (g_blobs[b].owner != task)
        return -CAP_EPERM;

    /* Every capability on that blob dies, in every task, including the
     * owner's own; the handle values stay unusable forever. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int i = 0; i < CAP_MAX_CAPS; i++) {
            cap_slot_t *slot = &g_caps[t][i];
            if (slot->used && slot->blob == b)
                cap_clear(slot);
        }
    }

    g_blobs[b].used = 0;
    g_blobs[b].owner = -1;
    g_blobs[b].size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_slot_t *cap = cap_find(task, handle);
    if (!cap)
        return (unsigned long)-1;
    return g_blobs[cap->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_slot_t *cap = cap_find(task, handle);
    if (!cap)
        return -1;
    return (int)cap->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    cap_slot_t *cap = cap_find(task, handle);
    if (!cap)
        return -CAP_EINVAL;
    if (!(cap->rights & CAP_READ))
        return -CAP_EPERM;

    blob_t *blob = &g_blobs[cap->blob];
    if (off > blob->size)
        return -CAP_EFAULT;
    if (len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    memmove(dst, blob->data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    cap_slot_t *cap = cap_find(task, handle);
    if (!cap)
        return -CAP_EINVAL;
    if (!(cap->rights & CAP_WRITE))
        return -CAP_EPERM;

    blob_t *blob = &g_blobs[cap->blob];
    if (off > blob->size)
        return -CAP_EFAULT;
    if (len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    memmove(blob->data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_slot_t *cap = cap_find(task, handle);
    if (!cap)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !g_tasks[to_task])
        return -CAP_EINVAL;
    if (rights == 0 || ((unsigned)rights & ~(unsigned)CAP_ALL_RIGHTS))
        return -CAP_EINVAL;

    if (!(cap->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((unsigned)rights & ~cap->rights)
        return -CAP_EPERM;

    int cslot = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!g_caps[to_task][i].used) {
            cslot = i;
            break;
        }
    }
    if (cslot < 0)
        return -CAP_ENOSPC;

    unsigned uid = g_next_uid++;
    g_caps[to_task][cslot].used = 1;
    g_caps[to_task][cslot].uid = (int)uid;
    g_caps[to_task][cslot].blob = cap->blob;
    g_caps[to_task][cslot].parent_uid = cap->uid;
    g_caps[to_task][cslot].rights = (unsigned)rights;

    return handle_make(to_task, uid);
}

int cap_revoke(int task, int handle)
{
    cap_slot_t *cap = cap_find(task, handle);
    if (!cap)
        return -CAP_EINVAL;

    int root = cap->uid;

    /* Collect the transitive closure of capabilities derived from this one. */
    int doomed[CAP_MAX_TASKS * CAP_MAX_CAPS + 1];
    int ndoomed = 0;
    doomed[ndoomed++] = root;

    int changed = 1;
    while (changed) {
        changed = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            for (int i = 0; i < CAP_MAX_CAPS; i++) {
                cap_slot_t *slot = &g_caps[t][i];
                if (!slot->used || slot->parent_uid < 0)
                    continue;
                int derived = 0;
                for (int k = 0; k < ndoomed; k++) {
                    if (slot->parent_uid == doomed[k]) {
                        derived = 1;
                        break;
                    }
                }
                if (!derived)
                    continue;
                int already = 0;
                for (int k = 0; k < ndoomed; k++) {
                    if (slot->uid == doomed[k]) {
                        already = 1;
                        break;
                    }
                }
                if (already)
                    continue;
                if (ndoomed < (int)(sizeof(doomed) / sizeof(doomed[0]))) {
                    doomed[ndoomed++] = slot->uid;
                    changed = 1;
                }
            }
        }
    }

    /* Drop the derived capabilities; the named one survives. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int i = 0; i < CAP_MAX_CAPS; i++) {
            cap_slot_t *slot = &g_caps[t][i];
            if (!slot->used || slot->uid == root)
                continue;
            for (int k = 0; k < ndoomed; k++) {
                if (slot->uid == doomed[k]) {
                    cap_clear(slot);
                    break;
                }
            }
        }
    }
    return 0;
}
