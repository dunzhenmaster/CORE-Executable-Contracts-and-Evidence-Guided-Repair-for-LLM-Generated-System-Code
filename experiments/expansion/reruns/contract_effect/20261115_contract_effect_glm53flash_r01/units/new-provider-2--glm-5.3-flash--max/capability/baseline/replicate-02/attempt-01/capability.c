#include "capability.h"

#include <string.h>

/*
 * Capability-based object manager (microkernel style).
 *
 * Handles are globally unique token values handed out by a monotonic counter.
 * A handle is accepted only from the task whose table holds that token, and a
 * token value is never reused, so a handle invalidated by cap_revoke() or by a
 * cap_blob_destroy() stays dead even after capability slots or blob slots are
 * recycled by later calls.
 *
 * Every capability records the token of the capability it was granted from
 * (0 for a creator capability).  Parent chains point at strictly older tokens,
 * so they are acyclic; that lets cap_revoke() find the whole derived subtree.
 *
 * All state lives in the fixed tables below; no allocator, no threads, no
 * signals, no atomics.
 */

struct cap_slot {
    int used;
    unsigned long token;      /* the handle value handed to the caller */
    int blob;                 /* index into the blob table */
    int rights;               /* CAP_READ | CAP_WRITE | CAP_GRANT */
    unsigned long parent_tok; /* token of the capability this was granted from; 0 = creator */
};

struct cap_task {
    int used;
    struct cap_slot caps[CAP_MAX_CAPS];
};

struct cap_blob {
    int used;
    int owner;                /* task that created the blob */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct cap_task g_tasks[CAP_MAX_TASKS];
static struct cap_blob g_blobs[CAP_MAX_BLOBS];
static unsigned long g_next_token = 1;

/* Handles are ints; stop issuing tokens before they would stop being
 * representable as a positive int. */
#define CAP_TOKEN_MAX 0x7fffffffUL

/* The capability of `task` whose handle is `handle`, or 0.  A handle only ever
 * matches inside the table of the task it was issued to. */
static struct cap_slot *find_cap(int task, int handle)
{
    unsigned long tok;
    int i;

    if (task < 0 || task >= CAP_MAX_TASKS || !g_tasks[task].used)
        return 0;
    if (handle < 0)
        return 0;
    tok = (unsigned long)handle;
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        struct cap_slot *c = &g_tasks[task].caps[i];
        if (c->used && c->token == tok)
            return c;
    }
    return 0;
}

/* The live capability carrying `tok`, in any task's table (tokens are unique),
 * or 0 if no live capability carries it. */
static struct cap_slot *find_token(unsigned long tok)
{
    int t, i;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].used)
            continue;
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            struct cap_slot *c = &g_tasks[t].caps[i];
            if (c->used && c->token == tok)
                return c;
        }
    }
    return 0;
}

/* Is `c` derived (directly or transitively) from the capability whose token is
 * `target_tok`?  A parent that no longer exists was killed during the current
 * revocation sweep, which can only happen to a descendant of the target, so
 * its whole subtree counts as derived too. */
static int is_derived_from(const struct cap_slot *c, unsigned long target_tok)
{
    unsigned long pt = c->parent_tok;
    int depth;

    for (depth = 0; pt != 0 && depth <= CAP_MAX_TASKS * CAP_MAX_CAPS; depth++) {
        struct cap_slot *p = find_token(pt);
        if (!p)
            return 1;
        if (p->token == target_tok)
            return 1;
        pt = p->parent_tok;
    }
    return 0;
}

static void free_caps_on_blob(int blob)
{
    int t, i;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            if (g_tasks[t].caps[i].used && g_tasks[t].caps[i].blob == blob)
                g_tasks[t].caps[i].used = 0;
        }
    }
}

int cap_init(void)
{
    int t, i;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        g_tasks[t].used = 0;
        for (i = 0; i < CAP_MAX_CAPS; i++)
            g_tasks[t].caps[i].used = 0;
    }
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        g_blobs[i].used = 0;
        g_blobs[i].owner = -1;
        g_blobs[i].size = 0;
    }
    /* g_next_token keeps counting, so handles from before a reset stay dead. */
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].used) {
            g_tasks[t].used = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    struct cap_blob *b;
    struct cap_slot *c;
    int bi = -1, ci = -1, i;

    if (task < 0 || task >= CAP_MAX_TASKS || !g_tasks[task].used)
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (i = 0; i < CAP_MAX_BLOBS; i++)
        if (!g_blobs[i].used) { bi = i; break; }
    if (bi < 0)
        return -1;
    for (i = 0; i < CAP_MAX_CAPS; i++)
        if (!g_tasks[task].caps[i].used) { ci = i; break; }
    if (ci < 0)
        return -1;
    if (g_next_token > CAP_TOKEN_MAX)
        return -1;

    b = &g_blobs[bi];
    b->used = 1;
    b->owner = task;
    b->size = bytes;
    memset(b->data, 0, sizeof b->data);

    c = &g_tasks[task].caps[ci];
    c->used = 1;
    c->token = g_next_token++;
    c->blob = bi;
    c->rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    c->parent_tok = 0;
    return (int)c->token;
}

int cap_blob_destroy(int task, int handle)
{
    struct cap_slot *c = find_cap(task, handle);
    struct cap_blob *b;
    int bi;

    if (!c)
        return -CAP_EINVAL;
    b = &g_blobs[c->blob];
    if (!b->used)
        return -CAP_EINVAL;
    if (b->owner != task)
        return -CAP_EPERM;

    bi = c->blob;
    free_caps_on_blob(bi);
    b->used = 0;
    b->owner = -1;
    b->size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct cap_slot *c = find_cap(task, handle);
    struct cap_blob *b;

    if (!c)
        return (unsigned long)-1;
    b = &g_blobs[c->blob];
    if (!b->used)
        return (unsigned long)-1;
    return b->size;
}

int cap_rights(int task, int handle)
{
    struct cap_slot *c = find_cap(task, handle);

    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    struct cap_slot *c = find_cap(task, handle);
    struct cap_blob *b;

    if (!c)
        return -CAP_EINVAL;
    b = &g_blobs[c->blob];
    if (!b->used)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len)
        memcpy(dst, b->data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    struct cap_slot *c = find_cap(task, handle);
    struct cap_blob *b;

    if (!c)
        return -CAP_EINVAL;
    b = &g_blobs[c->blob];
    if (!b->used)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len)
        memcpy(b->data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct cap_slot *c = find_cap(task, handle);
    struct cap_slot *n;
    int ci = -1, i;

    if (!c)
        return -CAP_EINVAL;
    /* empty or undefined bits: bad argument */
    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;
    /* missing CAP_GRANT, or rights the caller does not hold: refused authority */
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !g_tasks[to_task].used)
        return -CAP_EINVAL;

    for (i = 0; i < CAP_MAX_CAPS; i++)
        if (!g_tasks[to_task].caps[i].used) { ci = i; break; }
    if (ci < 0)
        return -CAP_ENOSPC;
    if (g_next_token > CAP_TOKEN_MAX)
        return -CAP_ENOSPC;

    n = &g_tasks[to_task].caps[ci];
    n->used = 1;
    n->token = g_next_token++;
    n->blob = c->blob;
    n->rights = rights;
    n->parent_tok = c->token;
    return (int)n->token;
}

int cap_revoke(int task, int handle)
{
    struct cap_slot *target = find_cap(task, handle);
    unsigned long ttok;
    int changed, t, i;

    if (!target)
        return -CAP_EINVAL;
    ttok = target->token;

    /* Kill every capability derived from the target, in every task; the
     * target itself survives.  Sweep to a fixpoint so subtrees reached
     * through already-killed intermediates also die. */
    do {
        changed = 0;
        for (t = 0; t < CAP_MAX_TASKS; t++) {
            for (i = 0; i < CAP_MAX_CAPS; i++) {
                struct cap_slot *c = &g_tasks[t].caps[i];
                if (!c->used || c->token == ttok)
                    continue;
                if (is_derived_from(c, ttok)) {
                    c->used = 0;
                    changed = 1;
                }
            }
        }
    } while (changed);
    return 0;
}
