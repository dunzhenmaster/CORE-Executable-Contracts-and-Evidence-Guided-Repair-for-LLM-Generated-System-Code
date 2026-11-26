#include "capability.h"

#include <string.h>

/*
 * Fixed-table capability manager. No allocator, no threads, no signals.
 *
 * A handle packs (generation, task id, slot): it is a token, never a raw
 * index. Generations are bumped whenever a capability slot or a blob slot is
 * freed, so a handle that was invalidated stays invalid even after the slot is
 * reused. A handle also names its owning task, so presenting another task's
 * handle fails as a bad handle.
 */

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define NO_PARENT      (-1)

#define HANDLE_SLOT_BITS  3
#define HANDLE_TASK_BITS  3
#define HANDLE_SLOT_MASK  ((1u << HANDLE_SLOT_BITS) - 1u)
#define HANDLE_TASK_SHIFT HANDLE_SLOT_BITS
#define HANDLE_GEN_SHIFT  (HANDLE_SLOT_BITS + HANDLE_TASK_BITS)

struct cap {
    int used;
    int blob_idx;
    unsigned int blob_gen;       /* generation of the blob when installed */
    int rights;                  /* CAP_READ / CAP_WRITE / CAP_GRANT */
    int parent_task;             /* capability this one was derived from */
    int parent_slot;
    unsigned int gen;            /* bumped every time this slot is reused */
};

struct task {
    int used;
    struct cap caps[CAP_MAX_CAPS];
};

struct blob {
    int used;
    int owner;
    unsigned long size;
    unsigned int gen;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct task g_tasks[CAP_MAX_TASKS];
static struct blob g_blobs[CAP_MAX_BLOBS];

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_tasks[task].used;
}

static void bump_gen(unsigned int *gen)
{
    (*gen)++;
    if (*gen == 0u)
        *gen = 1u;             /* 0 is reserved: no valid handle carries it */
}

static int make_handle(int task, int slot, unsigned int gen)
{
    return (int)(((unsigned int)gen << HANDLE_GEN_SHIFT) |
                 ((unsigned int)task << HANDLE_TASK_SHIFT) |
                 (unsigned int)slot);
}

/* Resolve a (task, handle) pair to a live capability, or NULL. */
static struct cap *resolve_cap(int task, int handle)
{
    if (!task_valid(task) || handle < 0)
        return 0;

    unsigned int h = (unsigned int)handle;
    int slot = (int)(h & HANDLE_SLOT_MASK);
    int htask = (int)((h >> HANDLE_TASK_SHIFT) & HANDLE_SLOT_MASK);
    unsigned int hgen = h >> HANDLE_GEN_SHIFT;

    if (htask != task || hgen == 0u)
        return 0;

    struct cap *c = &g_tasks[task].caps[slot];
    if (!c->used || c->gen != hgen)
        return 0;

    if (c->blob_idx < 0 || c->blob_idx >= CAP_MAX_BLOBS)
        return 0;

    struct blob *b = &g_blobs[c->blob_idx];
    if (!b->used || b->gen != c->blob_gen)
        return 0;

    return c;
}

int cap_init(void)
{
    memset(g_tasks, 0, sizeof g_tasks);
    memset(g_blobs, 0, sizeof g_blobs);
    return 0;
}

int cap_task_create(void)
{
    for (int i = 0; i < CAP_MAX_TASKS; i++) {
        if (!g_tasks[i].used) {
            g_tasks[i].used = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (!task_valid(task))
        return -1;
    if (bytes < 1ul || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    int blob_slot = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!g_blobs[i].used) {
            blob_slot = i;
            break;
        }
    }
    if (blob_slot < 0)
        return -1;

    int cap_slot = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!g_tasks[task].caps[i].used) {
            cap_slot = i;
            break;
        }
    }
    if (cap_slot < 0)
        return -1;                 /* nothing was touched yet */

    struct blob *b = &g_blobs[blob_slot];
    b->used = 1;
    b->owner = task;
    b->size = bytes;
    bump_gen(&b->gen);

    struct cap *c = &g_tasks[task].caps[cap_slot];
    c->used = 1;
    c->blob_idx = blob_slot;
    c->blob_gen = b->gen;
    c->rights = CAP_ALL_RIGHTS;
    c->parent_task = NO_PARENT;
    c->parent_slot = NO_PARENT;
    bump_gen(&c->gen);

    return make_handle(task, cap_slot, c->gen);
}

int cap_blob_destroy(int task, int handle)
{
    struct cap *c = resolve_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;

    struct blob *b = &g_blobs[c->blob_idx];
    if (b->owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob, in every task. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap *x = &g_tasks[t].caps[s];
            if (x->used && x->blob_idx == c->blob_idx) {
                x->used = 0;
                bump_gen(&x->gen);
            }
        }
    }

    b->used = 0;
    b->owner = -1;
    bump_gen(&b->gen);
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct cap *c = resolve_cap(task, handle);
    if (!c)
        return (unsigned long)-1;
    return g_blobs[c->blob_idx].size;
}

int cap_rights(int task, int handle)
{
    struct cap *c = resolve_cap(task, handle);
    if (!c)
        return -1;
    return c->rights;
}

/* Validate handle, right and byte range; return the cap or an error code. */
static struct cap *check_access(int task, int handle, unsigned long off,
                                unsigned long len, int need, long *err)
{
    struct cap *c = resolve_cap(task, handle);
    if (!c) {
        *err = -CAP_EINVAL;
        return 0;
    }
    if ((c->rights & need) != need) {
        *err = -CAP_EPERM;
        return 0;
    }

    struct blob *b = &g_blobs[c->blob_idx];
    /* off <= size and off + len <= size, without unsigned overflow. */
    if (off > b->size || len > b->size - off) {
        *err = -CAP_EFAULT;
        return 0;
    }

    *err = 0;
    return c;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    long err;
    struct cap *c = check_access(task, handle, off, len, CAP_READ, &err);
    if (!c)
        return err;
    if (len == 0ul)
        return 0;                   /* transfer nothing, do not touch dst */

    struct blob *b = &g_blobs[c->blob_idx];
    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    long err;
    struct cap *c = check_access(task, handle, off, len, CAP_WRITE, &err);
    if (!c)
        return err;
    if (len == 0ul)
        return 0;                   /* transfer nothing, do not touch src */

    struct blob *b = &g_blobs[c->blob_idx];
    memcpy(b->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    /* Empty rights or undefined bits are a bad argument. */
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;

    struct cap *c = resolve_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (!task_valid(to_task))
        return -CAP_EINVAL;

    if ((c->rights & CAP_GRANT) != CAP_GRANT)
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;          /* cannot confer rights we do not hold */

    int slot = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!g_tasks[to_task].caps[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -CAP_ENOSPC;

    int caller_slot = (int)((unsigned int)handle & HANDLE_SLOT_MASK);

    struct cap *n = &g_tasks[to_task].caps[slot];
    n->used = 1;
    n->blob_idx = c->blob_idx;
    n->blob_gen = c->blob_gen;
    n->rights = rights;
    n->parent_task = task;
    n->parent_slot = caller_slot;
    bump_gen(&n->gen);

    return make_handle(to_task, slot, n->gen);
}

int cap_revoke(int task, int handle)
{
    struct cap *root = resolve_cap(task, handle);
    if (!root)
        return -CAP_EINVAL;

    int root_slot = (int)((unsigned int)handle & HANDLE_SLOT_MASK);

    /* Fixed-size mark table: at most CAP_MAX_TASKS * CAP_MAX_CAPS entries. */
    int mark[CAP_MAX_TASKS][CAP_MAX_CAPS];
    memset(mark, 0, sizeof mark);

    /* Transitive closure over the parent links; the root itself is excluded. */
    int changed = 1;
    while (changed) {
        changed = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            for (int s = 0; s < CAP_MAX_CAPS; s++) {
                struct cap *c = &g_tasks[t].caps[s];
                if (!c->used || mark[t][s])
                    continue;
                if (t == task && s == root_slot)
                    continue;       /* the given capability survives */

                int pt = c->parent_task;
                int ps = c->parent_slot;
                int derived = 0;

                if (pt == task && ps == root_slot) {
                    derived = 1;    /* direct child of the root */
                } else if (pt >= 0 && pt < CAP_MAX_TASKS &&
                           ps >= 0 && ps < CAP_MAX_CAPS &&
                           mark[pt][ps]) {
                    derived = 1;    /* child of an already-marked cap */
                }

                if (derived) {
                    mark[t][s] = 1;
                    changed = 1;
                }
            }
        }
    }

    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            if (mark[t][s]) {
                struct cap *x = &g_tasks[t].caps[s];
                x->used = 0;
                bump_gen(&x->gen);
            }
        }
    }

    return 0;
}
