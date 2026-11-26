#include "capability.h"

#include <limits.h>
#include <string.h>

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define CAP_TOTAL_SLOTS (CAP_MAX_TASKS * CAP_MAX_CAPS)

typedef struct {
    int used;
    int blob;
    int rights;
    unsigned long uid;
    int has_parent;
    unsigned long parent;
} cap_slot_t;

typedef struct {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_t;

static blob_t g_blobs[CAP_MAX_BLOBS];
static cap_slot_t g_caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static int g_task_used[CAP_MAX_TASKS];
static unsigned long g_next_uid = 1;

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_task_used[task];
}

static int uid_in_use(unsigned long uid)
{
    int t, i;

    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (i = 0; i < CAP_MAX_CAPS; i++)
            if (g_caps[t][i].used && g_caps[t][i].uid == uid)
                return 1;
    return 0;
}

/* Handles are opaque tokens: each capability ever installed gets its own id so
 * that a stale handle can never match a later capability. */
static int uid_alloc(void)
{
    for (;;) {
        unsigned long uid;

        if (g_next_uid > (unsigned long)INT_MAX)
            g_next_uid = 1;
        uid = g_next_uid++;
        if (!uid_in_use(uid))
            return (int)uid;
    }
}

/* A handle is a task-local token: it resolves only inside the table of the
 * task that received it. */
static cap_slot_t *cap_find(int task, int handle)
{
    int i;

    if (!task_valid(task) || handle < 0)
        return NULL;
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        cap_slot_t *c = &g_caps[task][i];
        if (c->used && c->uid == (unsigned long)handle)
            return c;
    }
    return NULL;
}

static void cap_clear(cap_slot_t *c)
{
    c->used = 0;
    c->blob = -1;
    c->rights = 0;
    c->uid = 0;
    c->has_parent = 0;
    c->parent = 0;
}

int cap_init(void)
{
    int t, i;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        g_task_used[t] = 0;
        for (i = 0; i < CAP_MAX_CAPS; i++)
            cap_clear(&g_caps[t][i]);
    }
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        g_blobs[i].used = 0;
        g_blobs[i].owner = -1;
        g_blobs[i].size = 0;
    }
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
    int bi = -1, ci = -1, t, i;

    if (!task_valid(task))
        return -1;
    if (bytes == 0 || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    for (i = 0; i < CAP_MAX_BLOBS; i++)
        if (!g_blobs[i].used) { bi = i; break; }
    if (bi < 0)
        return -1;

    for (i = 0; i < CAP_MAX_CAPS; i++)
        if (!g_caps[task][i].used) { ci = i; break; }
    if (ci < 0)
        return -1;

    g_blobs[bi].used = 1;
    g_blobs[bi].owner = task;
    g_blobs[bi].size = bytes;
    memset(g_blobs[bi].data, 0, bytes);

    g_caps[task][ci].used = 1;
    g_caps[task][ci].blob = bi;
    g_caps[task][ci].rights = CAP_ALL_RIGHTS;
    g_caps[task][ci].uid = (unsigned long)uid_alloc();
    g_caps[task][ci].has_parent = 0;
    g_caps[task][ci].parent = 0;

    (void)t;
    return (int)g_caps[task][ci].uid;
}

int cap_blob_destroy(int task, int handle)
{
    cap_slot_t *c = cap_find(task, handle);
    blob_t *b;
    int blob, t, i;

    if (!c)
        return -CAP_EINVAL;
    b = &g_blobs[c->blob];
    if (!b->used)
        return -CAP_EINVAL;
    if (b->owner != task)
        return -CAP_EPERM;

    /* Snapshot the blob index: clearing the caller's own slot below would
     * otherwise reset c->blob and abort the sweep early. */
    blob = c->blob;

    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (i = 0; i < CAP_MAX_CAPS; i++)
            if (g_caps[t][i].used && g_caps[t][i].blob == blob)
                cap_clear(&g_caps[t][i]);

    b->used = 0;
    b->owner = -1;
    b->size = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_slot_t *c = cap_find(task, handle);

    if (!c)
        return (unsigned long)-1;
    return g_blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_slot_t *c = cap_find(task, handle);

    if (!c)
        return -1;
    return c->rights;
}

static long blob_access(int task, int handle, unsigned long off, void *dst,
                        const void *src, unsigned long len, int right)
{
    cap_slot_t *c = cap_find(task, handle);
    blob_t *b;
    unsigned long avail;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & right))
        return -CAP_EPERM;

    b = &g_blobs[c->blob];
    if (!b->used)
        return -CAP_EINVAL;

    if (off > b->size)
        return -CAP_EFAULT;
    avail = b->size - off;
    if (len > avail)
        return -CAP_EFAULT;

    if (len == 0)
        return 0;
    if ((right == CAP_READ && dst == NULL) || (right == CAP_WRITE && src == NULL))
        return -CAP_EFAULT;

    if (right == CAP_READ)
        memcpy(dst, b->data + off, (size_t)len);
    else
        memcpy(b->data + off, src, (size_t)len);
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    return blob_access(task, handle, off, dst, NULL, len, CAP_READ);
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    return blob_access(task, handle, off, NULL, src, len, CAP_WRITE);
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_slot_t *src;
    int i, h;

    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!task_valid(to_task))
        return -CAP_EINVAL;

    src = cap_find(task, handle);
    if (!src)
        return -CAP_EINVAL;

    if (!(src->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~src->rights) != 0)
        return -CAP_EPERM;

    for (i = 0; i < CAP_MAX_CAPS; i++)
        if (!g_caps[to_task][i].used)
            break;
    if (i == CAP_MAX_CAPS)
        return -CAP_ENOSPC;

    h = uid_alloc();
    g_caps[to_task][i].used = 1;
    g_caps[to_task][i].blob = src->blob;
    g_caps[to_task][i].rights = rights;
    g_caps[to_task][i].uid = (unsigned long)h;
    g_caps[to_task][i].has_parent = 1;
    g_caps[to_task][i].parent = src->uid;
    return h;
}

int cap_revoke(int task, int handle)
{
    cap_slot_t *tgt = cap_find(task, handle);
    unsigned long queue[CAP_TOTAL_SLOTS + 1];
    int qn = 0, t, i;

    if (!tgt)
        return -CAP_EINVAL;

    queue[qn++] = tgt->uid;
    while (qn > 0) {
        unsigned long uid = queue[--qn];

        for (t = 0; t < CAP_MAX_TASKS; t++) {
            for (i = 0; i < CAP_MAX_CAPS; i++) {
                cap_slot_t *c = &g_caps[t][i];

                if (!c->used || !c->has_parent || c->parent != uid)
                    continue;
                queue[qn++] = c->uid;
                cap_clear(c);
            }
        }
    }
    return 0;
}
