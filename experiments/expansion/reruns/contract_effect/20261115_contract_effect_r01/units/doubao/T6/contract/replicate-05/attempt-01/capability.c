#include <string.h>

#include "capability.h"

/*
 * Fixed-table capability manager.
 *
 * Handles are opaque tokens, never raw indices. A handle encodes the owning
 * task id, the capability slot and a per-slot generation number. Encoding the
 * task id makes a handle useless to any other task (even one holding a cap in
 * the same slot), and bumping the generation whenever a slot is freed makes
 * every invalidated handle permanently unusable, regardless of later slot or
 * blob reuse.
 */

#define SLOT_BITS 3                      /* log2(CAP_MAX_CAPS)  */
#define TASK_BITS 3                      /* log2(CAP_MAX_TASKS) */
#define SLOT_MASK ((1 << SLOT_BITS) - 1)
#define TASK_MASK ((1 << TASK_BITS) - 1)

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define MAX_CAPS_TOTAL (CAP_MAX_TASKS * CAP_MAX_CAPS)

struct cap {
    int used;
    int blob;                 /* index into blobs[] */
    int rights;
    unsigned long gen;        /* current generation of this slot */
    /* Identity of the capability this one was derived from (-1 if creator). */
    int parent_task;
    int parent_slot;
    unsigned long parent_gen;
};

struct task {
    int used;
    struct cap caps[CAP_MAX_CAPS];
};

struct blob {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct task tasks[CAP_MAX_TASKS];
static struct blob blobs[CAP_MAX_BLOBS];

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task].used;
}

static int make_handle(int task, int slot, unsigned long gen)
{
    return (int)(((gen << TASK_BITS | (unsigned long)task) << SLOT_BITS)
                 | (unsigned long)slot);
}

/* Resolve a (task, handle) pair to its live capability, or NULL. */
static struct cap *lookup_cap(int task, int handle)
{
    int slot;
    int encoded_task;
    unsigned long gen;
    struct cap *c;

    if (!task_valid(task) || handle < 0)
        return NULL;

    slot = handle & SLOT_MASK;
    encoded_task = (handle >> SLOT_BITS) & TASK_MASK;
    gen = (unsigned long)handle >> (SLOT_BITS + TASK_BITS);

    if (encoded_task != task || slot >= CAP_MAX_CAPS)
        return NULL;

    c = &tasks[task].caps[slot];
    if (!c->used || c->gen != gen)
        return NULL;

    return c;
}

static int cap_slot_of(int handle)
{
    return handle & SLOT_MASK;
}

static void invalidate(struct cap *c)
{
    c->used = 0;
    c->gen++;                /* old handles naming this slot die forever */
}

int cap_init(void)
{
    memset(tasks, 0, sizeof(tasks));
    memset(blobs, 0, sizeof(blobs));
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used) {
            memset(&tasks[t], 0, sizeof(tasks[t]));
            tasks[t].used = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b;
    int s;
    struct blob *bp;
    struct cap *c;

    if (!task_valid(task))
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    /* Validate every resource before touching state: no partial failures. */
    for (b = 0; b < CAP_MAX_BLOBS; b++)
        if (!blobs[b].used)
            break;
    if (b == CAP_MAX_BLOBS)
        return -1;

    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (!tasks[task].caps[s].used)
            break;
    if (s == CAP_MAX_CAPS)
        return -1;

    bp = &blobs[b];
    bp->used = 1;
    bp->owner = task;
    bp->size = bytes;

    c = &tasks[task].caps[s];
    /* Advance the generation rather than resetting it: handles issued for an
     * earlier occupant of this slot must never match a reused slot. */
    {
        unsigned long newgen = c->gen + 1;
        memset(c, 0, sizeof(*c));
        c->used = 1;
        c->blob = b;
        c->rights = CAP_ALL_RIGHTS;
        c->gen = newgen;
        c->parent_task = -1;
    }

    return make_handle(task, s, c->gen);
}

int cap_blob_destroy(int task, int handle)
{
    struct cap *c;
    struct blob *bp;
    int t;
    int s;

    c = lookup_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;

    bp = &blobs[c->blob];
    if (bp->owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability (in every task, owner included) on it. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap *other = &tasks[t].caps[s];
            if (other->used && other->blob == c->blob)
                invalidate(other);
        }
    }

    bp->used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct cap *c = lookup_cap(task, handle);

    if (c == NULL)
        return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    struct cap *c = lookup_cap(task, handle);

    if (c == NULL)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    struct cap *c = lookup_cap(task, handle);
    struct blob *bp;

    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    bp = &blobs[c->blob];

    /* Range check first: it applies even to zero-length transfers. */
    if (off > bp->size || len > bp->size - off)
        return -CAP_EFAULT;

    if (len == 0)
        return 0;                       /* pointer is not examined */
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy((unsigned char *)dst, bp->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    struct cap *c = lookup_cap(task, handle);
    struct blob *bp;

    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    bp = &blobs[c->blob];

    if (off > bp->size || len > bp->size - off)
        return -CAP_EFAULT;

    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(bp->data + off, (const unsigned char *)src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct cap *caller;
    struct cap *child;
    int s;

    caller = lookup_cap(task, handle);
    if (caller == NULL)
        return -CAP_EINVAL;
    if (!task_valid(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(caller->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~caller->rights) != 0)
        return -CAP_EPERM;

    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (!tasks[to_task].caps[s].used)
            break;
    if (s == CAP_MAX_CAPS)
        return -CAP_ENOSPC;

    child = &tasks[to_task].caps[s];
    {
        unsigned long newgen = child->gen + 1;
        memset(child, 0, sizeof(*child));
        child->used = 1;
        child->blob = caller->blob;
        child->rights = rights;
        child->gen = newgen;
        child->parent_task = task;
    }
    child->parent_slot = cap_slot_of(handle);
    child->parent_gen = caller->gen;

    return make_handle(to_task, s, child->gen);
}

int cap_revoke(int task, int handle)
{
    struct cap *root;
    struct cap *c;

    /* Identities queued for descendant scanning. */
    struct id_node {
        int task;
        int slot;
        unsigned long gen;
    } stack[MAX_CAPS_TOTAL];
    int count = 0;
    int head;
    int t;
    int s;

    root = lookup_cap(task, handle);
    if (root == NULL)
        return -CAP_EINVAL;

    stack[count].task = task;
    stack[count].slot = cap_slot_of(handle);
    stack[count].gen = root->gen;
    count++;

    /* BFS over the derivation forest; the root itself is never invalidated. */
    for (head = 0; head < count; head++) {
        for (t = 0; t < CAP_MAX_TASKS; t++) {
            if (!tasks[t].used)
                continue;
            for (s = 0; s < CAP_MAX_CAPS; s++) {
                c = &tasks[t].caps[s];
                if (!c->used)
                    continue;
                if (c->parent_task == stack[head].task &&
                    c->parent_slot == stack[head].slot &&
                    c->parent_gen == stack[head].gen) {
                    stack[count].task = t;
                    stack[count].slot = s;
                    stack[count].gen = c->gen;
                    count++;
                    invalidate(c);
                }
            }
        }
    }

    return 0;
}
