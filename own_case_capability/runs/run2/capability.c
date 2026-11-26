/*
 * capability.c -- capability-based object manager (microkernel style).
 *
 * All bookkeeping lives in fixed static tables; no allocator, no threads,
 * no signals, no filesystem.
 *
 * Handles are opaque tokens: a handle is encoded as
 *     handle = token * CAP_MAX_CAPS + slot_index
 * where `token` is a globally unique (never reused while the manager is
 * initialized) installation id stored in the capability slot itself.  A handle
 * is only accepted if, for the *given task*, the decoded slot is occupied and
 * its live token matches the decoded token.  That gives all three required
 * properties for free:
 *   - a handle minted for task A is rejected for task B even when B happens to
 *     hold a capability in the same slot index (B's token differs), and
 *   - once a slot is invalidated (revoked, blob destroyed) its token is gone, so
 *     the old handle stays unusable forever, and later reuse of that slot mints
 *     a fresh token that the old handle cannot match.
 */

#include "capability.h"

typedef struct {
    unsigned char in_use;   /* slot currently holds a capability */
    unsigned char blob;     /* index into g_blobs */
    unsigned char rights;   /* CAP_READ | CAP_WRITE | CAP_GRANT */
    unsigned long token;    /* installation id of this slot, 0 == never installed */
    unsigned long parent;   /* token of the capability this was derived from, 0 == root */
} cap_slot_t;

typedef struct {
    unsigned char in_use;
    int owner;              /* task that created the blob */
    unsigned long size;     /* 1 .. CAP_BLOB_BYTES */
    unsigned char data[CAP_BLOB_BYTES];
} blob_t;

typedef struct {
    unsigned char in_use;
    cap_slot_t caps[CAP_MAX_CAPS];
} task_t;

static task_t g_tasks[CAP_MAX_TASKS];
static blob_t g_blobs[CAP_MAX_BLOBS];
static unsigned long g_token;

/* Largest token whose handle still fits in a positive int. */
static unsigned long token_limit(void)
{
    return ((unsigned long)0x7FFFFFFFUL) / (unsigned long)CAP_MAX_CAPS - 1UL;
}

static int token_in_use(unsigned long tok)
{
    int t, s;
    if (tok == 0UL) return 1;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].in_use) continue;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (g_tasks[t].caps[s].in_use && g_tasks[t].caps[s].token == tok)
                return 1;
        }
    }
    return 0;
}

/* Allocate a fresh, currently unused installation token. */
static unsigned long next_token(void)
{
    unsigned long limit = token_limit();
    unsigned int guard = 0;

    for (;;) {
        if (g_token >= limit) g_token = 0UL;
        g_token++;
        if (!token_in_use(g_token)) return g_token;
        if (++guard > 0xFFFFFFF0U) return g_token; /* cannot happen: 48 slots */
    }
}

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_tasks[task].in_use;
}

static int make_handle(unsigned long tok, int slot)
{
    unsigned long h = tok * (unsigned long)CAP_MAX_CAPS + (unsigned long)slot;
    if (h > 0x7FFFFFFFUL) return -1; /* unreachable given token_limit() */
    return (int)h;
}

/* Resolve (task, handle) to a live capability slot, or NULL. */
static cap_slot_t *slot_for(int task, int handle)
{
    unsigned long h, tok;
    int idx;
    cap_slot_t *c;

    if (!task_valid(task)) return NULL;
    if (handle < 0) return NULL;
    h = (unsigned long)handle;
    idx = (int)(h % (unsigned long)CAP_MAX_CAPS);
    tok = h / (unsigned long)CAP_MAX_CAPS;
    if (tok == 0UL) return NULL;
    c = &g_tasks[task].caps[idx];
    if (!c->in_use || c->token != tok) return NULL;
    return c;
}

/* Install a capability in `task`'s table, deriving from `parent` (0 == root). */
static int install_cap(int task, int blob, int rights, unsigned long parent)
{
    int s;
    unsigned long tok;
    cap_slot_t *c;

    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_tasks[task].caps[s].in_use) break;
    }
    if (s == CAP_MAX_CAPS) return -1;

    tok = next_token();
    c = &g_tasks[task].caps[s];
    c->in_use = 1;
    c->blob = (unsigned char)blob;
    c->rights = (unsigned char)rights;
    c->token = tok;
    c->parent = parent;
    return make_handle(tok, s);
}

int cap_init(void)
{
    int t, b;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        int s;
        g_tasks[t].in_use = 0;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            g_tasks[t].caps[s].in_use = 0;
            g_tasks[t].caps[s].blob = 0;
            g_tasks[t].caps[s].rights = 0;
            g_tasks[t].caps[s].token = 0UL;
            g_tasks[t].caps[s].parent = 0UL;
        }
    }
    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        int i;
        g_blobs[b].in_use = 0;
        g_blobs[b].owner = -1;
        g_blobs[b].size = 0UL;
        for (i = 0; i < CAP_BLOB_BYTES; i++) g_blobs[b].data[i] = 0;
    }
    g_token = 0UL;
    return 0;
}

int cap_task_create(void)
{
    int t, s;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (g_tasks[t].in_use) continue;
        g_tasks[t].in_use = 1;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            g_tasks[t].caps[s].in_use = 0;
            g_tasks[t].caps[s].blob = 0;
            g_tasks[t].caps[s].rights = 0;
            g_tasks[t].caps[s].token = 0UL;
            g_tasks[t].caps[s].parent = 0UL;
        }
        return t;
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b, h;

    if (!task_valid(task)) return -1;
    if (bytes < 1UL || bytes > (unsigned long)CAP_BLOB_BYTES) return -1;

    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!g_blobs[b].in_use) break;
    }
    if (b == CAP_MAX_BLOBS) return -1;

    /* Install the capability first: if the table has no room, nothing changes. */
    h = install_cap(task, b, CAP_READ | CAP_WRITE | CAP_GRANT, 0UL);
    if (h < 0) return -1;

    g_blobs[b].in_use = 1;
    g_blobs[b].owner = task;
    g_blobs[b].size = bytes;
    return h;
}

int cap_blob_destroy(int task, int handle)
{
    cap_slot_t *c = slot_for(task, handle);
    int b, t, s;

    if (c == NULL) return -CAP_EINVAL;
    b = (int)c->blob;
    if (g_blobs[b].owner != task) return -CAP_EPERM;

    /* Invalidate every capability on this blob, in every task. */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].in_use) continue;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            cap_slot_t *o = &g_tasks[t].caps[s];
            if (o->in_use && (int)o->blob == b) {
                o->in_use = 0;
                o->token = 0UL;
                o->parent = 0UL;
                o->rights = 0;
            }
        }
    }
    g_blobs[b].in_use = 0;
    g_blobs[b].owner = -1;
    g_blobs[b].size = 0UL;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_slot_t *c = slot_for(task, handle);
    if (c == NULL) return (unsigned long)-1;
    return g_blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_slot_t *c = slot_for(task, handle);
    if (c == NULL) return -1;
    return (int)c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    cap_slot_t *c = slot_for(task, handle);
    blob_t *b;

    if (c == NULL) return -CAP_EINVAL;
    if ((c->rights & CAP_READ) == 0) return -CAP_EPERM;
    b = &g_blobs[c->blob];
    if (off > b->size) return -CAP_EFAULT;
    if (len == 0UL) return 0;
    if (len > b->size - off) return -CAP_EFAULT;
    if (dst == NULL) return -CAP_EFAULT;
    {
        unsigned char *d = (unsigned char *)dst;
        unsigned long i;
        for (i = 0; i < len; i++) d[i] = b->data[off + i];
    }
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    cap_slot_t *c = slot_for(task, handle);
    blob_t *b;

    if (c == NULL) return -CAP_EINVAL;
    if ((c->rights & CAP_WRITE) == 0) return -CAP_EPERM;
    b = &g_blobs[c->blob];
    if (off > b->size) return -CAP_EFAULT;
    if (len == 0UL) return 0;
    if (len > b->size - off) return -CAP_EFAULT;
    if (src == NULL) return -CAP_EFAULT;
    {
        const unsigned char *s = (const unsigned char *)src;
        unsigned long i;
        for (i = 0; i < len; i++) b->data[off + i] = s[i];
    }
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_slot_t *c = slot_for(task, handle);
    int h;

    if (c == NULL) return -CAP_EINVAL;
    if (!task_valid(to_task)) return -CAP_EINVAL;
    /* Empty request or bits we do not know about: a bad argument. */
    if (rights <= 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;
    /* Refusals of authority: no CAP_GRANT to pass on, or asking for more
     * than the caller holds. */
    if ((c->rights & CAP_GRANT) == 0) return -CAP_EPERM;
    if ((rights & ~c->rights) != 0) return -CAP_EPERM;

    h = install_cap(to_task, (int)c->blob, rights, c->token);
    if (h < 0) return -CAP_ENOSPC;
    return h;
}

int cap_revoke(int task, int handle)
{
    cap_slot_t *c = slot_for(task, handle);
    unsigned long root, doomed[CAP_MAX_TASKS * CAP_MAX_CAPS + 1];
    int ndoom = 0;
    int changed, t, s, i;

    if (c == NULL) return -CAP_EINVAL;
    root = c->token;             /* the given capability survives */
    doomed[ndoom++] = root;

    do {
        changed = 0;
        for (t = 0; t < CAP_MAX_TASKS; t++) {
            if (!g_tasks[t].in_use) continue;
            for (s = 0; s < CAP_MAX_CAPS; s++) {
                cap_slot_t *o = &g_tasks[t].caps[s];
                if (!o->in_use) continue;
                if (o->token == root) continue;      /* keep the root alive */
                if (o->parent == 0UL) continue;
                for (i = 0; i < ndoom; i++) {
                    if (doomed[i] == o->parent) break;
                }
                if (i == ndoom) continue;            /* parent not doomed */
                doomed[ndoom++] = o->token;
                o->in_use = 0;
                o->token = 0UL;
                o->parent = 0UL;
                o->rights = 0;
                changed = 1;
            }
        }
    } while (changed);

    return 0;
}
