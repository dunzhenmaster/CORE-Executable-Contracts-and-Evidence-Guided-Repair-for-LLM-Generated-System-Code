#include <string.h>

#include "capability.h"

/*
 * Fixed-table capability manager.
 *
 * A handle is an opaque token: (serial << CAP_SLOT_BITS) | slot. The serial makes
 * handles unique over time, so a stale handle can never match a reused slot.
 * A capability remembers the blob slot it refers to *and* that blob slot's
 * generation, so blob-slot reuse never resurrects an old capability.
 */

#define CAP_SLOT_BITS     4
#define CAP_SLOT_MASK     0xF
#define CAP_ALL_RIGHTS    (CAP_READ | CAP_WRITE | CAP_GRANT)
/* Keep (serial << CAP_SLOT_BITS) | slot inside a positive int. */
#define CAP_HANDLE_SERIAL_MAX 0x07FFFFFFu
#define CAP_WALK_LIMIT    (CAP_MAX_TASKS * CAP_MAX_CAPS + 1)

typedef struct {
    int used;      /* blob slot in use */
    int owner;     /* owning task id */
    unsigned long size;
    unsigned gen;
    unsigned char data[CAP_BLOB_BYTES];
} Blob;

typedef struct {
    int used;
    int blob;          /* blob slot index */
    unsigned blob_gen; /* generation of that blob slot */
    int rights;
    int handle;        /* the token handed out for this slot */
    int parent_task;   /* -1 for a root capability */
    int parent_handle;
} Cap;

typedef struct {
    int used;
    Cap caps[CAP_MAX_CAPS];
} Task;

static Task g_tasks[CAP_MAX_TASKS];
static Blob g_blobs[CAP_MAX_BLOBS];
static unsigned g_handle_serial; /* last handle serial handed out */
static unsigned g_blob_gen;      /* last blob generation handed out */

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_tasks[task].used;
}

static int new_handle(int slot)
{
    if (g_handle_serial == 0 || g_handle_serial >= CAP_HANDLE_SERIAL_MAX)
        g_handle_serial = 1;
    else
        g_handle_serial++;
    return (int)((g_handle_serial << CAP_SLOT_BITS) | (unsigned)slot);
}

static int new_gen(void)
{
    g_blob_gen++;
    if (g_blob_gen == 0)
        g_blob_gen = 1;
    return 0;
}

/* Resolve a handle for a task. Returns NULL when the capability is not valid in
 * that task's table (wrong task, revoked, invalidated, garbage). */
static Cap *cap_lookup(int task, int handle, Blob **blob_out)
{
    Cap *cap;
    Blob *blob;
    int slot;

    if (!task_valid(task))
        return NULL;
    if (handle < 0)
        return NULL;
    slot = handle & CAP_SLOT_MASK;
    if (slot >= CAP_MAX_CAPS)
        return NULL;
    cap = &g_tasks[task].caps[slot];
    if (!cap->used || cap->handle != handle)
        return NULL;
    if (cap->blob < 0 || cap->blob >= CAP_MAX_BLOBS)
        return NULL;
    blob = &g_blobs[cap->blob];
    if (!blob->used || blob->gen != cap->blob_gen)
        return NULL;
    if (blob_out)
        *blob_out = blob;
    return cap;
}

int cap_init(void)
{
    memset(g_tasks, 0, sizeof g_tasks);
    memset(g_blobs, 0, sizeof g_blobs);
    g_handle_serial = 0;
    g_blob_gen = 0;
    return 0;
}

int cap_task_create(void)
{
    int task;

    for (task = 0; task < CAP_MAX_TASKS; task++) {
        if (!g_tasks[task].used) {
            memset(&g_tasks[task], 0, sizeof g_tasks[task]);
            g_tasks[task].used = 1;
            return task;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    Blob *blob;
    Cap *cap;
    int bi, slot;

    if (!task_valid(task))
        return -1;
    if (bytes < 1 || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    for (bi = 0; bi < CAP_MAX_BLOBS; bi++)
        if (!g_blobs[bi].used)
            break;
    if (bi >= CAP_MAX_BLOBS)
        return -1;

    for (slot = 0; slot < CAP_MAX_CAPS; slot++)
        if (!g_tasks[task].caps[slot].used)
            break;
    if (slot >= CAP_MAX_CAPS)
        return -1;

    new_gen();
    blob = &g_blobs[bi];
    memset(blob, 0, sizeof *blob);
    blob->used = 1;
    blob->owner = task;
    blob->size = bytes;
    blob->gen = g_blob_gen;

    cap = &g_tasks[task].caps[slot];
    memset(cap, 0, sizeof *cap);
    cap->used = 1;
    cap->blob = bi;
    cap->blob_gen = blob->gen;
    cap->rights = CAP_ALL_RIGHTS;
    cap->handle = new_handle(slot);
    cap->parent_task = -1;
    cap->parent_handle = -1;
    return cap->handle;
}

int cap_blob_destroy(int task, int handle)
{
    Blob *blob = NULL;
    Cap *cap;
    int bi, t, s;
    unsigned gen;

    cap = cap_lookup(task, handle, &blob);
    if (!cap)
        return -CAP_EINVAL;
    if (blob->owner != task)
        return -CAP_EPERM;

    bi = cap->blob;
    gen = cap->blob_gen;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].used)
            continue;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            Cap *other = &g_tasks[t].caps[s];
            if (other->used && other->blob == bi && other->blob_gen == gen)
                other->used = 0;
        }
    }
    memset(&g_blobs[bi], 0, sizeof g_blobs[bi]);
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    Blob *blob = NULL;

    if (!cap_lookup(task, handle, &blob))
        return (unsigned long)-1;
    return blob->size;
}

int cap_rights(int task, int handle)
{
    Cap *cap = cap_lookup(task, handle, NULL);

    if (!cap)
        return -1;
    return cap->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    Blob *blob = NULL;
    Cap *cap = cap_lookup(task, handle, &blob);

    if (!cap)
        return -CAP_EINVAL;
    if (!(cap->rights & CAP_READ))
        return -CAP_EPERM;
    if (off > blob->size)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!dst)
        return -CAP_EFAULT;
    if (len > blob->size - off)
        return -CAP_EFAULT;
    memcpy(dst, blob->data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    Blob *blob = NULL;
    Cap *cap = cap_lookup(task, handle, &blob);

    if (!cap)
        return -CAP_EINVAL;
    if (!(cap->rights & CAP_WRITE))
        return -CAP_EPERM;
    if (off > blob->size)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!src)
        return -CAP_EFAULT;
    if (len > blob->size - off)
        return -CAP_EFAULT;
    memcpy(blob->data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    Blob *blob = NULL;
    Cap *cap = cap_lookup(task, handle, &blob);
    Cap *child;
    int slot;

    (void)blob;
    if (!cap)
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(cap->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~cap->rights) != 0)
        return -CAP_EPERM;
    if (!task_valid(to_task))
        return -CAP_EINVAL;

    for (slot = 0; slot < CAP_MAX_CAPS; slot++)
        if (!g_tasks[to_task].caps[slot].used)
            break;
    if (slot >= CAP_MAX_CAPS)
        return -CAP_ENOSPC;

    child = &g_tasks[to_task].caps[slot];
    memset(child, 0, sizeof *child);
    child->used = 1;
    child->blob = cap->blob;
    child->blob_gen = cap->blob_gen;
    child->rights = rights;
    child->handle = new_handle(slot);
    child->parent_task = task;
    child->parent_handle = cap->handle;
    return child->handle;
}

/* Does the capability at (task, slot) descend from (anc_task, anc_handle)? */
static int descends_from(int task, int slot, int anc_task, int anc_handle)
{
    int t = task, s = slot;
    int steps;

    for (steps = 0; steps < CAP_WALK_LIMIT; steps++) {
        Cap *cap = &g_tasks[t].caps[s];
        int pt = cap->parent_task;
        int ph = cap->parent_handle;

        if (pt < 0)
            return 0;
        if (pt == anc_task && ph == anc_handle)
            return 1;
        if (!task_valid(pt) || ph < 0)
            return 0;
        s = ph & CAP_SLOT_MASK;
        if (s >= CAP_MAX_CAPS)
            return 0;
        t = pt;
        if (!g_tasks[t].caps[s].used || g_tasks[t].caps[s].handle != ph)
            return 0;
    }
    return 0;
}

int cap_revoke(int task, int handle)
{
    unsigned char dead[CAP_MAX_TASKS][CAP_MAX_CAPS];
    int target_handle;
    int t, s;

    if (!cap_lookup(task, handle, NULL))
        return -CAP_EINVAL;
    target_handle = handle;

    memset(dead, 0, sizeof dead);
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].used)
            continue;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            Cap *cap = &g_tasks[t].caps[s];
            if (!cap->used)
                continue;
            if (t == task && cap->handle == target_handle)
                continue; /* the given capability itself survives */
            if (descends_from(t, s, task, target_handle))
                dead[t][s] = 1;
        }
    }

    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (s = 0; s < CAP_MAX_CAPS; s++)
            if (dead[t][s])
                g_tasks[t].caps[s].used = 0;

    return 0;
}
