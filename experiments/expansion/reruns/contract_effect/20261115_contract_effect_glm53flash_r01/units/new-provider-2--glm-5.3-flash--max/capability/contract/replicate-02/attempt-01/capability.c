/*
 * capability.c — capability-based object manager (contract-first implementation).
 *
 * Implements the rules and guarantees of contract.md on top of the interface
 * declared in task/capability.h:
 *
 *  - Tasks are principals; blobs are byte buffers owned by the task that
 *    created them; every access goes through a capability slot in the calling
 *    task's own capability table.
 *  - Handles are opaque, globally unique tokens. A handle is only valid for
 *    the task that received it, so passing it with another task id is a bad
 *    handle (-CAP_EINVAL) no matter what that other task happens to hold.
 *  - The token source is monotonic and never reset or reused: once a
 *    capability is invalidated (revoked, or its blob destroyed) its handle
 *    value can never validate again, even if a blob slot or a capability slot
 *    is later taken over by a new cap_blob_create / cap_grant.
 *  - Grants record the capability they derive from; cap_revoke walks that
 *    derivation graph transitively across every task and invalidates all
 *    descendants while the invoked capability itself survives.
 *
 * All bookkeeping lives in the fixed tables below: no system allocator, no
 * threads, no signals, no atomics or memory barriers, no filesystem access.
 */

#include "capability.h"

#include <string.h>

/* ---- fixed tables ---- */

struct cap_slot {
    int token;   /* globally unique handle value, > 0; 0 = slot free */
    int blob;    /* index into blobs[] designated by this capability */
    int rights;  /* CAP_READ | CAP_WRITE | CAP_GRANT actually held */
    int parent;  /* token of the capability this one derives from; 0 = root */
};

struct task_slot {
    int used;
    struct cap_slot caps[CAP_MAX_CAPS];
};

struct blob_slot {
    int used;
    int owner;                 /* task id that created the blob */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct task_slot tasks[CAP_MAX_TASKS];
static struct blob_slot blobs[CAP_MAX_BLOBS];

/*
 * Monotonic token source. Deliberately not reset by cap_init(): tokens are
 * never issued twice, which is what makes invalidated handle values stay
 * permanently unusable.
 */
static long next_token = 1;

static void cap_clear(struct cap_slot *c)
{
    c->token = 0;
    c->blob = -1;
    c->rights = 0;
    c->parent = 0;
}

/* Resolve (task, handle) to the live capability it designates. A handle is
 * valid only for the task that received it: tokens are globally unique, so a
 * handle minted for another task can never match a slot here. */
static struct cap_slot *find_cap(int task, int handle)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return NULL;
    if (handle <= 0)
        return NULL;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        struct cap_slot *c = &tasks[task].caps[s];
        if (c->token == handle)
            return c;
    }
    return NULL;
}

/* ---- lifecycle ---- */

int cap_init(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        tasks[t].used = 0;
        for (int s = 0; s < CAP_MAX_CAPS; s++)
            cap_clear(&tasks[t].caps[s]);
    }
    for (int b = 0; b < CAP_MAX_BLOBS; b++) {
        blobs[b].used = 0;
        blobs[b].owner = -1;
        blobs[b].size = 0;
        memset(blobs[b].data, 0, CAP_BLOB_BYTES);
    }
    return 0;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used) {
            tasks[t].used = 1;
            for (int s = 0; s < CAP_MAX_CAPS; s++)
                cap_clear(&tasks[t].caps[s]);
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !tasks[task].used)
        return -1;
    if (bytes == 0 || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    /* Validate every resource before committing any of it: no partial state. */
    int bslot = -1;
    for (int b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!blobs[b].used) {
            bslot = b;
            break;
        }
    }
    if (bslot < 0)
        return -1;

    int cslot = -1;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (tasks[task].caps[s].token == 0) {
            cslot = s;
            break;
        }
    }
    if (cslot < 0)
        return -1;

    struct blob_slot *b = &blobs[bslot];
    b->used = 1;
    b->owner = task;
    b->size = bytes;
    memset(b->data, 0, CAP_BLOB_BYTES);

    struct cap_slot *c = &tasks[task].caps[cslot];
    c->token = (int)next_token++;
    c->blob = bslot;
    c->rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    c->parent = 0;
    return c->token;
}

int cap_blob_destroy(int task, int handle)
{
    struct cap_slot *c = find_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;

    /* Ownership, not rights: a non-owner is refused even with every right. */
    struct blob_slot *b = &blobs[c->blob];
    if (b->owner != task)
        return -CAP_EPERM;

    int victim = c->blob;
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap_slot *d = &tasks[t].caps[s];
            if (d->token != 0 && d->blob == victim)
                cap_clear(d);
        }
    }

    b->used = 0;
    b->owner = -1;
    b->size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct cap_slot *c = find_cap(task, handle);
    if (c == NULL)
        return (unsigned long)-1;
    return blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    struct cap_slot *c = find_cap(task, handle);
    if (c == NULL)
        return -1;
    return c->rights;
}

/* ---- byte access ---- */

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    struct cap_slot *c = find_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    struct blob_slot *b = &blobs[c->blob];

    /* Range check first, written overflow-safely, and it precedes the
     * zero-length short-circuit: off > size faults even with len == 0.
     * Nothing is written unless every check has passed. */
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;                /* transfers nothing, pointer not examined */
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    struct cap_slot *c = find_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    struct blob_slot *b = &blobs[c->blob];

    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(b->data + off, src, len);
    return (long)len;
}

/* ---- grant and revoke ---- */

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct cap_slot *c = find_cap(task, handle);
    if (c == NULL)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !tasks[to_task].used)
        return -CAP_EINVAL;
    /* Empty or undefined-bit requests are bad arguments, not authority
     * refusals. */
    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;

    /* Authority: the caller needs CAP_GRANT and may not confer rights it does
     * not hold itself. */
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    int slot = -1;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (tasks[to_task].caps[s].token == 0) {
            slot = s;
            break;
        }
    }
    if (slot < 0)
        return -CAP_ENOSPC;      /* nothing partially installed */

    struct cap_slot *n = &tasks[to_task].caps[slot];
    n->token = (int)next_token++;
    n->blob = c->blob;
    n->rights = rights;
    n->parent = c->token;        /* derived from the caller's capability */
    return n->token;
}

int cap_revoke(int task, int handle)
{
    struct cap_slot *root = find_cap(task, handle);
    if (root == NULL)
        return -CAP_EINVAL;

    /*
     * Worklist of tokens whose children must die. The invoked capability is
     * only the starting point and itself survives: it is never invalidated
     * here because a capability's parent always predates it, so the root can
     * never appear as the child of one of its own descendants.
     */
    int queue[CAP_MAX_TASKS * CAP_MAX_CAPS + 1];
    int qn = 0;
    queue[qn++] = root->token;

    for (int qi = 0; qi < qn; qi++) {
        int parent = queue[qi];
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            for (int s = 0; s < CAP_MAX_CAPS; s++) {
                struct cap_slot *c = &tasks[t].caps[s];
                if (c->token != 0 && c->parent == parent) {
                    if (qn < (int)(sizeof(queue) / sizeof(queue[0])))
                        queue[qn++] = c->token;
                    cap_clear(c);
                }
            }
        }
    }
    return 0;
}
