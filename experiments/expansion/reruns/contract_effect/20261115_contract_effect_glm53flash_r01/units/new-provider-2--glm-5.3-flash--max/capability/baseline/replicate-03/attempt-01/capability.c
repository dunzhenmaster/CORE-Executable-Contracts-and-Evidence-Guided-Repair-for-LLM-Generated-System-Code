#include "capability.h"

#include <string.h>

/*
 * Allocator-free, fixed-table implementation of the capability layer
 * declared in capability.h.
 *
 * Handles are global capability-instance tokens (monotonically increasing,
 * never reused).  Every capability lives in exactly one task's table and
 * records the token of the capability it was derived from (0 for the root
 * capability installed by cap_blob_create).  Because tokens are never
 * reused, a handle invalidated by cap_revoke() or by cap_blob_destroy()
 * can never become valid again, even when slots are handed out again later.
 */

struct cap_slot {
    int used;
    long id;      /* instance token; unique, > 0 */
    long parent;  /* token of the capability this one derives from, 0 = root */
    int blob;     /* index into cap_blobs */
    int rights;   /* CAP_READ | CAP_WRITE | CAP_GRANT */
};

struct cap_task {
    int used;
    struct cap_slot caps[CAP_MAX_CAPS];
};

struct cap_blob {
    int used;
    int owner;              /* owning task id */
    unsigned long size;     /* usable range is [0, size) */
    unsigned char data[CAP_BLOB_BYTES];
};

static struct cap_task cap_tasks[CAP_MAX_TASKS];
static struct cap_blob cap_blobs[CAP_MAX_BLOBS];
static unsigned char cap_mark[CAP_MAX_TASKS][CAP_MAX_CAPS]; /* revoke scratch */
static long cap_next_id = 1;

static int task_live(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && cap_tasks[task].used != 0;
}

/* Resolve (task, handle) to a capability slot in that task's own table.
 * Returns the slot index, or -1 when the handle is not valid for the task. */
static int cap_lookup(int task, int handle)
{
    int i;

    if (!task_live(task) || handle <= 0)
        return -1;
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        struct cap_slot *s = &cap_tasks[task].caps[i];
        if (s->used != 0 && s->id == (long)handle)
            return i;
    }
    return -1;
}

int cap_init(void)
{
    memset(cap_tasks, 0, sizeof cap_tasks);
    memset(cap_blobs, 0, sizeof cap_blobs);
    memset(cap_mark, 0, sizeof cap_mark);
    cap_next_id = 1;
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (cap_tasks[t].used == 0) {
            memset(&cap_tasks[t], 0, sizeof cap_tasks[t]);
            cap_tasks[t].used = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    struct cap_slot *s;
    int b, c;

    if (!task_live(task))
        return -1;
    if (bytes == 0 || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++)
        if (cap_blobs[b].used == 0)
            break;
    if (b == CAP_MAX_BLOBS)
        return -1; /* no free blob slot */
    for (c = 0; c < CAP_MAX_CAPS; c++)
        if (cap_tasks[task].caps[c].used == 0)
            break;
    if (c == CAP_MAX_CAPS)
        return -1; /* no free capability slot in the owner's table */

    memset(&cap_blobs[b], 0, sizeof cap_blobs[b]);
    cap_blobs[b].used = 1;
    cap_blobs[b].owner = task;
    cap_blobs[b].size = bytes;

    s = &cap_tasks[task].caps[c];
    memset(s, 0, sizeof *s);
    s->used = 1;
    s->id = cap_next_id++;
    s->parent = 0;
    s->blob = b;
    s->rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    return (int)s->id;
}

int cap_blob_destroy(int task, int handle)
{
    int c, b, t, i;

    c = cap_lookup(task, handle);
    if (c < 0)
        return -CAP_EINVAL; /* the task does not hold this capability */
    b = cap_tasks[task].caps[c].blob;
    if (cap_blobs[b].owner != task)
        return -CAP_EPERM; /* only the owning task may destroy */

    /* every capability on this blob, in every task, dies with it */
    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (i = 0; i < CAP_MAX_CAPS; i++)
            if (cap_tasks[t].caps[i].used != 0 &&
                cap_tasks[t].caps[i].blob == b)
                cap_tasks[t].caps[i].used = 0;
    cap_blobs[b].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int c = cap_lookup(task, handle);

    if (c < 0)
        return (unsigned long)-1;
    return cap_blobs[cap_tasks[task].caps[c].blob].size;
}

int cap_rights(int task, int handle)
{
    int c = cap_lookup(task, handle);

    if (c < 0)
        return -1;
    return cap_tasks[task].caps[c].rights;
}

static long cap_io(int task, int handle, unsigned long off, int writing,
                   void *dst, const void *src, unsigned long len)
{
    struct cap_slot *s;
    struct cap_blob *bl;
    int c;

    c = cap_lookup(task, handle);
    if (c < 0)
        return -CAP_EINVAL;
    s = &cap_tasks[task].caps[c];
    bl = &cap_blobs[s->blob];
    if ((s->rights & (writing ? CAP_WRITE : CAP_READ)) == 0)
        return -CAP_EPERM;
    /* need off <= size and off + len <= size, without overflow */
    if (off > bl->size || len > bl->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0; /* nothing transferred, pointer not examined */
    if (writing ? src == NULL : dst == NULL)
        return -CAP_EFAULT;
    if (writing)
        memcpy(bl->data + off, src, (size_t)len);
    else
        memcpy(dst, bl->data + off, (size_t)len);
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    return cap_io(task, handle, off, 0, dst, NULL, len);
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    return cap_io(task, handle, off, 1, NULL, src, len);
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct cap_slot *src, *dst;
    int c, slot;

    c = cap_lookup(task, handle);
    if (c < 0)
        return -CAP_EINVAL;
    src = &cap_tasks[task].caps[c];

    /* empty request or undefined bits: bad argument */
    if (rights == 0 ||
        (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;
    /* missing CAP_GRANT on the caller, or over-broad request: refusal */
    if ((src->rights & CAP_GRANT) == 0 || (rights & ~src->rights) != 0)
        return -CAP_EPERM;
    if (!task_live(to_task))
        return -CAP_EINVAL;

    for (slot = 0; slot < CAP_MAX_CAPS; slot++)
        if (cap_tasks[to_task].caps[slot].used == 0)
            break;
    if (slot == CAP_MAX_CAPS)
        return -CAP_ENOSPC;

    dst = &cap_tasks[to_task].caps[slot];
    memset(dst, 0, sizeof *dst);
    dst->used = 1;
    dst->id = cap_next_id++;
    dst->parent = src->id;
    dst->blob = src->blob;
    dst->rights = rights;
    return (int)dst->id;
}

static int marked_cap_exists(long id)
{
    int t, i;

    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (i = 0; i < CAP_MAX_CAPS; i++)
            if (cap_tasks[t].used != 0 && cap_mark[t][i] != 0 &&
                cap_tasks[t].caps[i].used != 0 &&
                cap_tasks[t].caps[i].id == id)
                return 1;
    return 0;
}

int cap_revoke(int task, int handle)
{
    int c, t, i, changed;
    long target;

    c = cap_lookup(task, handle);
    if (c < 0)
        return -CAP_EINVAL;
    target = cap_tasks[task].caps[c].id;

    /* Mark every live capability whose parent chain reaches the target.
     * Child tokens are always greater than their parent's, so the target
     * itself can never be marked: it survives. */
    memset(cap_mark, 0, sizeof cap_mark);
    do {
        changed = 0;
        for (t = 0; t < CAP_MAX_TASKS; t++) {
            if (cap_tasks[t].used == 0)
                continue;
            for (i = 0; i < CAP_MAX_CAPS; i++) {
                struct cap_slot *s = &cap_tasks[t].caps[i];
                if (s->used == 0 || cap_mark[t][i] != 0)
                    continue;
                if (s->parent == target ||
                    (s->parent != 0 && marked_cap_exists(s->parent))) {
                    cap_mark[t][i] = 1;
                    changed = 1;
                }
            }
        }
    } while (changed != 0);

    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (i = 0; i < CAP_MAX_CAPS; i++)
            if (cap_mark[t][i] != 0)
                cap_tasks[t].caps[i].used = 0;
    return 0;
}
