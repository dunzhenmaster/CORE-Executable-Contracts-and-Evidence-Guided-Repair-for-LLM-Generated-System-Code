/*
 * capability.c - capability-based object manager.
 *
 * Model: tasks are principals; blobs are byte buffers owned by the task that
 * created them. A task reaches a blob only through a capability: a slot in
 * that task's own capability table. Handles are opaque tokens, valid only for
 * the task that received them.
 *
 * All bookkeeping lives in fixed tables below; no system allocator, no
 * threads, no signals, no atomics.
 */

#include "capability.h"

#include <string.h>

#define CAP_SLOT_MASK (CAP_MAX_CAPS - 1) /* CAP_MAX_CAPS == 8, power of two */
#define HANDLE_SHIFT  3

struct cap_slot {
    int in_use;
    unsigned long id;     /* globally unique capability id, never reused */
    unsigned long parent; /* id of the capability this one was derived from;
                           * 0 = root (creator's capability) */
    int blob;             /* blob table index */
    int rights;
};

struct task {
    int in_use;
    struct cap_slot caps[CAP_MAX_CAPS];
};

struct blob {
    int in_use;
    int owner; /* task id that owns the blob */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct task tasks[CAP_MAX_TASKS];
static struct blob blobs[CAP_MAX_BLOBS];
static unsigned long next_id; /* starts at 1; 0 means "no parent" */

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task].in_use;
}

/*
 * Resolve (task, handle) to a capability slot, or NULL if the handle is not a
 * token this task holds. The handle encodes the slot index plus a globally
 * unique id, so a handle from another task (even one holding a capability in
 * the same slot) never resolves, and an invalidated handle stays invalid even
 * after its slot or blob is reused.
 */
static struct cap_slot *resolve(int task, int handle)
{
    int slot;
    unsigned long id;

    if (!task_valid(task) || handle < 0)
        return NULL;
    slot = handle & CAP_SLOT_MASK;
    id = (unsigned long)handle >> HANDLE_SHIFT;
    if (slot >= CAP_MAX_CAPS)
        return NULL;
    if (!tasks[task].caps[slot].in_use)
        return NULL;
    if (tasks[task].caps[slot].id != id)
        return NULL;
    return &tasks[task].caps[slot];
}

static int encode_handle(unsigned long id, int slot)
{
    return (int)((id << HANDLE_SHIFT) | (unsigned)slot);
}

int cap_init(void)
{
    memset(tasks, 0, sizeof(tasks));
    memset(blobs, 0, sizeof(blobs));
    next_id = 1;
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].in_use) {
            tasks[t].in_use = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b = -1;
    int s = -1;
    int i;

    if (!task_valid(task))
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].in_use) {
            b = i;
            break;
        }
    }
    if (b < 0)
        return -1;

    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (!tasks[task].caps[i].in_use) {
            s = i;
            break;
        }
    }
    if (s < 0)
        return -1; /* no free capability slot: leave no partial state */

    blobs[b].in_use = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    memset(blobs[b].data, 0, sizeof(blobs[b].data));

    tasks[task].caps[s].in_use = 1;
    tasks[task].caps[s].id = next_id++;
    tasks[task].caps[s].parent = 0;
    tasks[task].caps[s].blob = b;
    tasks[task].caps[s].rights = CAP_READ | CAP_WRITE | CAP_GRANT;

    return encode_handle(tasks[task].caps[s].id, s);
}

int cap_blob_destroy(int task, int handle)
{
    struct cap_slot *c = resolve(task, handle);
    int t, s;

    if (!c)
        return -CAP_EINVAL;
    if (blobs[c->blob].owner != task)
        return -CAP_EPERM;

    /* invalidate every capability on this blob in every task */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].in_use)
            continue;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (tasks[t].caps[s].in_use &&
                tasks[t].caps[s].blob == c->blob)
                tasks[t].caps[s].in_use = 0;
        }
    }
    blobs[c->blob].in_use = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct cap_slot *c = resolve(task, handle);

    if (!c)
        return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    struct cap_slot *c = resolve(task, handle);

    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    struct cap_slot *c = resolve(task, handle);
    struct blob *b;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;
    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    struct cap_slot *c = resolve(task, handle);
    struct blob *b;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;
    memcpy(b->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct cap_slot *c = resolve(task, handle);
    int s = -1;
    int i;

    if (!c)
        return -CAP_EINVAL;
    if (!task_valid(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (!tasks[to_task].caps[i].in_use) {
            s = i;
            break;
        }
    }
    if (s < 0)
        return -CAP_ENOSPC; /* leave no partial state */

    tasks[to_task].caps[s].in_use = 1;
    tasks[to_task].caps[s].id = next_id++;
    tasks[to_task].caps[s].parent = c->id;
    tasks[to_task].caps[s].blob = c->blob;
    tasks[to_task].caps[s].rights = rights;

    return encode_handle(tasks[to_task].caps[s].id, s);
}

/* Find the id of the capability that `id` was derived from (0 = none). */
static unsigned long parent_of(unsigned long id)
{
    int t, s;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (tasks[t].caps[s].in_use && tasks[t].caps[s].id == id)
                return tasks[t].caps[s].parent;
        }
    }
    return 0;
}

/* Is the capability `child_id` derived (directly or transitively) from
 * `ancestor`? The child itself is not counted. */
static int derived_from(unsigned long child_id, unsigned long ancestor)
{
    unsigned long cur = parent_of(child_id);

    while (cur != 0) {
        if (cur == ancestor)
            return 1;
        cur = parent_of(cur);
    }
    return 0;
}

int cap_revoke(int task, int handle)
{
    struct cap_slot *c = resolve(task, handle);
    unsigned long target;
    unsigned long doomed[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int ndoomed = 0;
    int t, s, k;

    if (!c)
        return -CAP_EINVAL;
    target = c->id;

    /*
     * Decide first, clear afterwards. derived_from() walks parent links
     * through parent_of(), which only sees capabilities that are still in
     * use; clearing an intermediate capability while scanning would break
     * the walk for its descendants and let them escape the cascade. So
     * collect the full transitive closure of derived ids in one pass over
     * the untouched tables, then invalidate those ids in a second pass.
     */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (tasks[t].caps[s].in_use &&
                derived_from(tasks[t].caps[s].id, target))
                doomed[ndoomed++] = tasks[t].caps[s].id;
        }
    }

    for (k = 0; k < ndoomed; k++) {
        for (t = 0; t < CAP_MAX_TASKS; t++) {
            for (s = 0; s < CAP_MAX_CAPS; s++) {
                if (tasks[t].caps[s].in_use &&
                    tasks[t].caps[s].id == doomed[k]) {
                    tasks[t].caps[s].in_use = 0;
                    break;
                }
            }
        }
    }
    return 0;
}
