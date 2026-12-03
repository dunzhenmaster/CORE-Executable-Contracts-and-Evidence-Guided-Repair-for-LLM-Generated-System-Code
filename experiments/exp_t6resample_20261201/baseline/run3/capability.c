#include "capability.h"

#include <string.h>

/*
 * Self-contained capability object manager.
 *
 * All state lives in the fixed tables below.  Handles are opaque monotonic
 * tokens (never raw indices and never reused), so a stale handle -- from a
 * revoked capability, a destroyed blob, or a previous cap_init() -- simply
 * fails the lookup.  Every capability stores the task that owns the slot, so a
 * handle presented with the wrong task id is a bad handle.
 */

#define CAP_TOTAL (CAP_MAX_TASKS * CAP_MAX_CAPS)
#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

typedef struct {
    int in_use;
    int task;               /* task whose table owns this slot */
    int blob;               /* blob table index */
    unsigned blob_gen;      /* blob generation this cap was made against */
    int rights;
    int parent;             /* flat index of parent cap, -1 for a root */
    int parent_handle;      /* parent's token, guards against slot reuse */
    int handle;             /* opaque token handed to callers */
} cap_entry;

typedef struct {
    int in_use;
    int owner;              /* owning task */
    unsigned long size;
    unsigned gen;
    unsigned char data[CAP_BLOB_BYTES];
} blob_entry;

static cap_entry g_caps[CAP_TOTAL];
static blob_entry g_blobs[CAP_MAX_BLOBS];
static int g_task_used[CAP_MAX_TASKS];

/* These two are intentionally not reset by cap_init(): keeping them monotonic
 * guarantees that tokens and generations from before a reset never alias
 * objects created afterwards. */
static unsigned g_blob_gen;
static int g_next_handle = 1;

static int handle_in_use(int h)
{
    int i;

    for (i = 0; i < CAP_TOTAL; i++) {
        if (g_caps[i].in_use && g_caps[i].handle == h)
            return 1;
    }
    return 0;
}

static int handle_alloc(void)
{
    int h = g_next_handle;
    int guard = 0;

    if (h < 1)
        h = 1;
    while (handle_in_use(h)) {
        h++;
        if (h < 1)
            h = 1;
        if (++guard > 2 * CAP_TOTAL)
            return -1; /* cannot happen with the fixed tables */
    }
    g_next_handle = (h == 2147483647) ? 1 : h + 1;
    return h;
}

static int cap_find(int task, int handle)
{
    int i;

    if (handle < 0)
        return -1;
    if (task < 0 || task >= CAP_MAX_TASKS)
        return -1;
    for (i = 0; i < CAP_TOTAL; i++) {
        if (g_caps[i].in_use && g_caps[i].handle == handle)
            return g_caps[i].task == task ? i : -1;
    }
    return -1;
}

static blob_entry *cap_blob_of(int ci)
{
    cap_entry *c = &g_caps[ci];
    blob_entry *b;

    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS)
        return NULL;
    b = &g_blobs[c->blob];
    if (!b->in_use || b->gen != c->blob_gen)
        return NULL;
    return b;
}

static int free_slot(int task)
{
    int s;

    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_caps[task * CAP_MAX_CAPS + s].in_use)
            return s;
    }
    return -1;
}

int cap_init(void)
{
    memset(g_caps, 0, sizeof g_caps);
    memset(g_blobs, 0, sizeof g_blobs);
    memset(g_task_used, 0, sizeof g_task_used);
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_task_used[t]) {
            g_task_used[t] = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int bi = -1;
    int slot;
    int h;
    unsigned gen;
    blob_entry *b;
    cap_entry *c;

    if (task < 0 || task >= CAP_MAX_TASKS || !g_task_used[task])
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (bi = 0; bi < CAP_MAX_BLOBS; bi++) {
        if (!g_blobs[bi].in_use)
            break;
    }
    if (bi == CAP_MAX_BLOBS)
        return -1;

    slot = free_slot(task);
    if (slot < 0)
        return -1;

    h = handle_alloc();
    if (h < 0)
        return -1;

    g_blob_gen++;
    if (g_blob_gen == 0)
        g_blob_gen = 1;
    gen = g_blob_gen;

    b = &g_blobs[bi];
    memset(b, 0, sizeof *b);
    b->in_use = 1;
    b->owner = task;
    b->size = bytes;
    b->gen = gen;

    c = &g_caps[task * CAP_MAX_CAPS + slot];
    c->in_use = 1;
    c->task = task;
    c->blob = bi;
    c->blob_gen = gen;
    c->rights = CAP_ALL_RIGHTS;
    c->parent = -1;
    c->parent_handle = -1;
    c->handle = h;
    return h;
}

int cap_blob_destroy(int task, int handle)
{
    int ci = cap_find(task, handle);
    blob_entry *b;
    int bi;
    unsigned gen;
    int i;

    if (ci < 0)
        return -CAP_EINVAL;
    b = cap_blob_of(ci);
    if (b == NULL)
        return -CAP_EINVAL;
    if (b->owner != task)
        return -CAP_EPERM;

    bi = (int)(b - g_blobs);
    gen = b->gen;
    b->in_use = 0;

    /* Invalidate every capability on this blob, in every task. */
    for (i = 0; i < CAP_TOTAL; i++) {
        if (g_caps[i].in_use && g_caps[i].blob == bi &&
            g_caps[i].blob_gen == gen) {
            g_caps[i].in_use = 0;
        }
    }
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int ci = cap_find(task, handle);
    blob_entry *b;

    if (ci < 0)
        return (unsigned long)-1;
    b = cap_blob_of(ci);
    if (b == NULL)
        return (unsigned long)-1;
    return b->size;
}

int cap_rights(int task, int handle)
{
    int ci = cap_find(task, handle);

    if (ci < 0)
        return -1;
    if (cap_blob_of(ci) == NULL)
        return -1;
    return g_caps[ci].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int ci = cap_find(task, handle);
    cap_entry *c;
    blob_entry *b;

    if (ci < 0)
        return -CAP_EINVAL;
    c = &g_caps[ci];
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    b = cap_blob_of(ci);
    if (b == NULL)
        return -CAP_EINVAL;
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;
    memcpy(dst, b->data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    int ci = cap_find(task, handle);
    cap_entry *c;
    blob_entry *b;

    if (ci < 0)
        return -CAP_EINVAL;
    c = &g_caps[ci];
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    b = cap_blob_of(ci);
    if (b == NULL)
        return -CAP_EINVAL;
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;
    memcpy(b->data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int ci = cap_find(task, handle);
    cap_entry *c;
    blob_entry *b;
    int slot;
    int h;
    cap_entry *n;
    int bi;
    unsigned gen;

    if (ci < 0)
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !g_task_used[to_task])
        return -CAP_EINVAL;

    c = &g_caps[ci];
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    b = cap_blob_of(ci);
    if (b == NULL)
        return -CAP_EINVAL;

    slot = free_slot(to_task);
    if (slot < 0)
        return -CAP_ENOSPC;

    h = handle_alloc();
    if (h < 0)
        return -CAP_ENOSPC;

    bi = c->blob;
    gen = c->blob_gen;

    n = &g_caps[to_task * CAP_MAX_CAPS + slot];
    n->in_use = 1;
    n->task = to_task;
    n->blob = bi;
    n->blob_gen = gen;
    n->rights = rights;
    n->parent = ci;
    n->parent_handle = c->handle;
    n->handle = h;
    return h;
}

int cap_revoke(int task, int handle)
{
    int ci = cap_find(task, handle);
    static unsigned char mark[CAP_TOTAL];
    int changed;
    int i;

    if (ci < 0)
        return -CAP_EINVAL;

    memset(mark, 0, sizeof mark);
    mark[ci] = 1;
    do {
        changed = 0;
        for (i = 0; i < CAP_TOTAL; i++) {
            cap_entry *c = &g_caps[i];

            if (mark[i] || !c->in_use || c->parent < 0)
                continue;
            if (c->parent >= CAP_TOTAL)
                continue;
            if (mark[c->parent] && g_caps[c->parent].in_use &&
                g_caps[c->parent].handle == c->parent_handle) {
                mark[i] = 1;
                changed = 1;
            }
        }
    } while (changed);

    for (i = 0; i < CAP_TOTAL; i++) {
        if (mark[i] && i != ci)
            g_caps[i].in_use = 0;
    }
    return 0;
}
