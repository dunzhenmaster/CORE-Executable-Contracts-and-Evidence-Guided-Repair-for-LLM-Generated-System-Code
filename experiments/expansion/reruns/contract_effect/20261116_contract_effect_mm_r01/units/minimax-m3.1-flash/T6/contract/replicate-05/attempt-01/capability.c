#include <string.h>

#include "capability.h"

#define CAP_TOKEN_NONE 0ULL

typedef struct {
    int used;
    unsigned long long token;     /* globally unique, never reused */
    unsigned long long parent;    /* token of the capability we were derived from */
    int rights;
    int blob;
    unsigned long long blob_gen;
} cap_slot_t;

typedef struct {
    int used;
    int owner;
    unsigned long size;
    unsigned long long gen;
    unsigned char data[CAP_BLOB_BYTES];
} blob_t;

static int g_task_used[CAP_MAX_TASKS];
static cap_slot_t g_caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static blob_t g_blobs[CAP_MAX_BLOBS];
static unsigned long long g_next_token = 1;
static unsigned long long g_next_blob_gen = 1;

static cap_slot_t *cap_find_by_token(unsigned long long token)
{
    int t, i;

    if (token == CAP_TOKEN_NONE)
        return NULL;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            if (g_caps[t][i].used && g_caps[t][i].token == token)
                return &g_caps[t][i];
        }
    }
    return NULL;
}

/* A handle is a token that only the task that received it may use. */
static cap_slot_t *cap_lookup(int task, int handle)
{
    int i;

    if (task < 0 || task >= CAP_MAX_TASKS || !g_task_used[task])
        return NULL;
    if (handle <= 0)
        return NULL;
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (g_caps[task][i].used && g_caps[task][i].token == (unsigned long long)handle)
            return &g_caps[task][i];
    }
    return NULL;
}

static int blob_of(const cap_slot_t *cap, int *idx)
{
    if (cap->blob < 0 || cap->blob >= CAP_MAX_BLOBS)
        return 0;
    if (!g_blobs[cap->blob].used || g_blobs[cap->blob].gen != cap->blob_gen)
        return 0;
    *idx = cap->blob;
    return 1;
}

static cap_slot_t *cap_install(int task, int blob, unsigned long long blob_gen,
                               int rights, unsigned long long parent)
{
    int i;

    for (i = 0; i < CAP_MAX_CAPS; i++) {
        cap_slot_t *s = &g_caps[task][i];
        if (s->used)
            continue;
        s->used = 1;
        s->token = g_next_token++;
        s->parent = parent;
        s->rights = rights;
        s->blob = blob;
        s->blob_gen = blob_gen;
        return s;
    }
    return NULL;
}

static void cap_drop(cap_slot_t *s)
{
    s->used = 0;
    s->token = CAP_TOKEN_NONE;
    s->parent = CAP_TOKEN_NONE;
    s->rights = 0;
    s->blob = -1;
    s->blob_gen = 0;
}

static int cap_has_ancestor(const cap_slot_t *c, unsigned long long target)
{
    unsigned long long p = c->parent;

    while (p != CAP_TOKEN_NONE) {
        cap_slot_t *pc;
        if (p == target)
            return 1;
        pc = cap_find_by_token(p);
        if (pc == NULL)
            return 0;
        p = pc->parent;
    }
    return 0;
}

int cap_init(void)
{
    memset(g_task_used, 0, sizeof(g_task_used));
    memset(g_caps, 0, sizeof(g_caps));
    memset(g_blobs, 0, sizeof(g_blobs));
    return 0;
}

int cap_task_create(void)
{
    int i;

    for (i = 0; i < CAP_MAX_TASKS; i++) {
        if (!g_task_used[i]) {
            g_task_used[i] = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int bi, ci, i;
    blob_t *b;
    cap_slot_t *s;

    if (task < 0 || task >= CAP_MAX_TASKS || !g_task_used[task])
        return -1;
    if (bytes == 0 || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    bi = -1;
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!g_blobs[i].used) {
            bi = i;
            break;
        }
    }
    if (bi < 0)
        return -1;

    for (ci = 0; ci < CAP_MAX_CAPS; ci++)
        if (!g_caps[task][ci].used)
            break;
    if (ci == CAP_MAX_CAPS)
        return -1;

    b = &g_blobs[bi];
    b->used = 1;
    b->owner = task;
    b->size = bytes;
    b->gen = g_next_blob_gen++;
    memset(b->data, 0, sizeof(b->data));

    s = cap_install(task, bi, b->gen, CAP_READ | CAP_WRITE | CAP_GRANT, CAP_TOKEN_NONE);
    if (s == NULL) {
        b->used = 0;
        b->owner = -1;
        b->size = 0;
        return -1;
    }
    return (int)s->token;
}

int cap_blob_destroy(int task, int handle)
{
    cap_slot_t *c;
    blob_t *b;
    int bi, t, i;

    c = cap_lookup(task, handle);
    if (c == NULL || !blob_of(c, &bi))
        return -CAP_EINVAL;

    b = &g_blobs[bi];
    if (b->owner != task)
        return -CAP_EPERM;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            cap_slot_t *s = &g_caps[t][i];
            if (s->used && s->blob == bi && s->blob_gen == b->gen)
                cap_drop(s);
        }
    }

    b->used = 0;
    b->owner = -1;
    b->size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_slot_t *c;
    int bi;

    c = cap_lookup(task, handle);
    if (c == NULL || !blob_of(c, &bi))
        return (unsigned long)-1;
    return g_blobs[bi].size;
}

int cap_rights(int task, int handle)
{
    cap_slot_t *c;
    int bi;

    c = cap_lookup(task, handle);
    if (c == NULL || !blob_of(c, &bi))
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    cap_slot_t *c;
    int bi;
    unsigned long size;

    c = cap_lookup(task, handle);
    if (c == NULL || !blob_of(c, &bi))
        return -(long)CAP_EINVAL;
    if ((c->rights & CAP_READ) == 0)
        return -(long)CAP_EPERM;

    size = g_blobs[bi].size;
    if (off > size || len > size - off)
        return -(long)CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -(long)CAP_EFAULT;

    memcpy(dst, g_blobs[bi].data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    cap_slot_t *c;
    int bi;
    unsigned long size;

    c = cap_lookup(task, handle);
    if (c == NULL || !blob_of(c, &bi))
        return -(long)CAP_EINVAL;
    if ((c->rights & CAP_WRITE) == 0)
        return -(long)CAP_EPERM;

    size = g_blobs[bi].size;
    if (off > size || len > size - off)
        return -(long)CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -(long)CAP_EFAULT;

    memcpy(g_blobs[bi].data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_slot_t *c;
    cap_slot_t *s;
    int bi;
    const int all_rights = CAP_READ | CAP_WRITE | CAP_GRANT;

    c = cap_lookup(task, handle);
    if (c == NULL || !blob_of(c, &bi))
        return -(int)CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !g_task_used[to_task])
        return -(int)CAP_EINVAL;
    if (rights == 0 || (rights & ~all_rights) != 0)
        return -(int)CAP_EINVAL;

    if ((c->rights & CAP_GRANT) == 0)
        return -(int)CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -(int)CAP_EPERM;

    s = cap_install(to_task, bi, c->blob_gen, rights, c->token);
    if (s == NULL)
        return -(int)CAP_ENOSPC;

    return (int)s->token;
}

int cap_revoke(int task, int handle)
{
    cap_slot_t *c;
    unsigned long long target;
    cap_slot_t *doomed[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int ndoomed = 0;
    int t, i, bi;

    c = cap_lookup(task, handle);
    if (c == NULL || !blob_of(c, &bi))
        return -(int)CAP_EINVAL;

    target = c->token;

    /* collect descendants first, so that dropping one does not break the
     * parent chain of another */
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            cap_slot_t *s = &g_caps[t][i];
            if (s->used && s->token != target && cap_has_ancestor(s, target))
                doomed[ndoomed++] = s;
        }
    }
    for (i = 0; i < ndoomed; i++)
        cap_drop(doomed[i]);
    return 0;
}
