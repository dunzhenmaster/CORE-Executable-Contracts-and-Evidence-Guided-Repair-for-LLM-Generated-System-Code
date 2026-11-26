#include <string.h>

#include "capability.h"

/*
 * Fixed-table capability manager. No allocation, no threads, no signals.
 *
 * A handle is a globally monotonic token stored inside the capability slot it
 * names. Lookup is always scoped to a single task's own table, so a token is
 * only ever valid for the task whose slot holds it; reusing a slot mints a new
 * token, which keeps old (destroyed/revoked) handles permanently bad.
 *
 * Derivation is recorded as the parent capability's token: while a capability
 * is live, every capability on its ancestor chain is live as well, because
 * revocation removes a whole subtree at once and blob destruction removes
 * every capability on that blob at once.
 */

#define RIGHTS_MASK (CAP_READ | CAP_WRITE | CAP_GRANT)
#define NO_PARENT   (-1)

struct cap {
    int used;
    int token;          /* opaque handle value */
    int blob;           /* index into blobs[] */
    int rights;         /* CAP_* bitmask */
    int parent;         /* parent token, or NO_PARENT */
};

struct task {
    int used;
    struct cap caps[CAP_MAX_CAPS];
};

struct blob {
    int used;
    int owner;          /* owning task id */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct task tasks[CAP_MAX_TASKS];
static struct blob blobs[CAP_MAX_BLOBS];
static int next_token;

/* Locate a capability token in one task's table. Returns slot or -1. */
static int find_cap(int task, int handle)
{
    int i;

    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return -1;

    for (i = 0; i < CAP_MAX_CAPS; i++) {
        struct cap *c = &tasks[task].caps[i];
        if (c->used && c->token == handle)
            return i;
    }
    return -1;
}

/* Locate a token in any task's table. Returns 0 and fills out_task, out_slot, or -1. */
static int find_token(int token, int *out_task, int *out_slot)
{
    int t, i;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            struct cap *c = &tasks[t].caps[i];
            if (c->used && c->token == token) {
                *out_task = t;
                *out_slot = i;
                return 0;
            }
        }
    }
    return -1;
}

static int first_free_cap(int task)
{
    int i;

    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (!tasks[task].caps[i].used)
            return i;
    }
    return -1;
}

/* True if `ancestor` sits on the capability's parent chain. */
static int is_descendant(int ancestor, int task, int slot)
{
    int parent = tasks[task].caps[slot].parent;

    while (parent != NO_PARENT) {
        int pt, ps;

        if (parent == ancestor)
            return 1;
        if (find_token(parent, &pt, &ps) != 0)
            return 0;
        parent = tasks[pt].caps[ps].parent;
    }
    return 0;
}

int cap_init(void)
{
    memset(tasks, 0, sizeof(tasks));
    memset(blobs, 0, sizeof(blobs));
    next_token = 1;
    return 0;
}

int cap_task_create(void)
{
    int i;

    for (i = 0; i < CAP_MAX_TASKS; i++) {
        if (!tasks[i].used) {
            tasks[i].used = 1;
            memset(tasks[i].caps, 0, sizeof(tasks[i].caps));
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b, slot;

    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!blobs[b].used)
            break;
    }
    if (b == CAP_MAX_BLOBS)
        return -1;

    slot = first_free_cap(task);
    if (slot < 0)
        return -1;

    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;

    tasks[task].caps[slot].used = 1;
    tasks[task].caps[slot].token = next_token++;
    tasks[task].caps[slot].blob = b;
    tasks[task].caps[slot].rights = RIGHTS_MASK;
    tasks[task].caps[slot].parent = NO_PARENT;

    return tasks[task].caps[slot].token;
}

int cap_blob_destroy(int task, int handle)
{
    int slot = find_cap(task, handle);
    int b, t, i;

    if (slot < 0)
        return -CAP_EINVAL;

    b = tasks[task].caps[slot].blob;
    if (blobs[b].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            struct cap *c = &tasks[t].caps[i];
            if (c->used && c->blob == b)
                memset(c, 0, sizeof(*c));
        }
    }

    memset(&blobs[b], 0, sizeof(blobs[b]));
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int slot = find_cap(task, handle);

    if (slot < 0)
        return (unsigned long)-1;

    return blobs[tasks[task].caps[slot].blob].size;
}

int cap_rights(int task, int handle)
{
    int slot = find_cap(task, handle);

    if (slot < 0)
        return -1;

    return tasks[task].caps[slot].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int slot = find_cap(task, handle);
    struct cap *c;
    struct blob *b;

    if (slot < 0)
        return -CAP_EINVAL;

    c = &tasks[task].caps[slot];
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;

    if (len == 0)
        return 0;

    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    int slot = find_cap(task, handle);
    struct cap *c;
    struct blob *b;

    if (slot < 0)
        return -CAP_EINVAL;

    c = &tasks[task].caps[slot];
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;

    if (len == 0)
        return 0;

    memcpy(b->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int slot, dst_slot;
    struct cap *src;

    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !tasks[to_task].used)
        return -CAP_EINVAL;

    /* Empty rights or undefined bits are bad arguments. */
    if (rights == 0 || (rights & ~RIGHTS_MASK) != 0)
        return -CAP_EINVAL;

    slot = find_cap(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;

    src = &tasks[task].caps[slot];

    /* Missing CAP_GRANT, or asking for rights the caller lacks. */
    if (!(src->rights & CAP_GRANT) || (rights & ~src->rights) != 0)
        return -CAP_EPERM;

    dst_slot = first_free_cap(to_task);
    if (dst_slot < 0)
        return -CAP_ENOSPC;

    tasks[to_task].caps[dst_slot].used = 1;
    tasks[to_task].caps[dst_slot].token = next_token++;
    tasks[to_task].caps[dst_slot].blob = src->blob;
    tasks[to_task].caps[dst_slot].rights = rights;
    tasks[to_task].caps[dst_slot].parent = src->token;

    return tasks[to_task].caps[dst_slot].token;
}

int cap_revoke(int task, int handle)
{
    int slot = find_cap(task, handle);
    int root, t, i;

    if (slot < 0)
        return -CAP_EINVAL;

    root = handle;

    /*
     * Collect and remove the whole derived subtree in one pass while every
     * ancestor chain is still intact. The root capability itself survives.
     */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            struct cap *c = &tasks[t].caps[i];
            if (c->used && c->token != root &&
                is_descendant(root, t, i)) {
                memset(c, 0, sizeof(*c));
            }
        }
    }

    return 0;
}
