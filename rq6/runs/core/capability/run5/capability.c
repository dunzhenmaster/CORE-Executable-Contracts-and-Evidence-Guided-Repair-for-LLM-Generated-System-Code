#include "capability.h"

#include <string.h>

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

typedef struct {
    int active;
    int token;        /* opaque handle value; never reused */
    int blob;         /* index into g_blobs */
    int rights;
    int parent_task;  /* -1 for a capability created by cap_blob_create */
    int parent_token;
} cap_slot;

typedef struct {
    int active;
    cap_slot caps[CAP_MAX_CAPS];
} task_slot;

typedef struct {
    int active;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_slot;

static task_slot g_tasks[CAP_MAX_TASKS];
static blob_slot g_blobs[CAP_MAX_BLOBS];

/*
 * Monotonic token source. It is deliberately not reset by cap_init: handle
 * values must never be reusable, even across a reset of the tables.
 */
static int g_next_token = 1;

static int valid_task(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_tasks[task].active;
}

static cap_slot *find_cap(int task, int handle)
{
    int i;

    if (!valid_task(task) || handle < 0)
        return NULL;
    for (i = 0; i < CAP_MAX_CAPS; i++) {
        cap_slot *c = &g_tasks[task].caps[i];
        if (c->active && c->token == handle)
            return c;
    }
    return NULL;
}

static cap_slot *find_cap_by_token(int token, int *out_task)
{
    int t, i;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].active)
            continue;
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            cap_slot *c = &g_tasks[t].caps[i];
            if (c->active && c->token == token) {
                if (out_task)
                    *out_task = t;
                return c;
            }
        }
    }
    return NULL;
}

static cap_slot *free_cap_slot(int task)
{
    int i;

    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (!g_tasks[task].caps[i].active)
            return &g_tasks[task].caps[i];
    }
    return NULL;
}

static int free_blob_slot(void)
{
    int i;

    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!g_blobs[i].active)
            return i;
    }
    return -1;
}

static void invalidate_blob_caps(int blob)
{
    int t, i;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].active)
            continue;
        for (i = 0; i < CAP_MAX_CAPS; i++) {
            cap_slot *c = &g_tasks[t].caps[i];
            if (c->active && c->blob == blob)
                c->active = 0;
        }
    }
}

int cap_init(void)
{
    memset(g_tasks, 0, sizeof(g_tasks));
    memset(g_blobs, 0, sizeof(g_blobs));
    return 0;
}

int cap_task_create(void)
{
    int i, j;

    for (i = 0; i < CAP_MAX_TASKS; i++) {
        if (!g_tasks[i].active) {
            g_tasks[i].active = 1;
            for (j = 0; j < CAP_MAX_CAPS; j++)
                memset(&g_tasks[i].caps[j], 0, sizeof(g_tasks[i].caps[j]));
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int blob;
    cap_slot *c;

    if (!valid_task(task))
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    blob = free_blob_slot();
    if (blob < 0)
        return -1;
    c = free_cap_slot(task);
    if (!c)
        return -1;

    g_blobs[blob].active = 1;
    g_blobs[blob].owner = task;
    g_blobs[blob].size = bytes;
    memset(g_blobs[blob].data, 0, sizeof(g_blobs[blob].data));

    c->active = 1;
    c->token = g_next_token++;
    c->blob = blob;
    c->rights = CAP_ALL_RIGHTS;
    c->parent_task = -1;
    c->parent_token = -1;

    return c->token;
}

int cap_blob_destroy(int task, int handle)
{
    cap_slot *c = find_cap(task, handle);
    int blob;

    if (!c)
        return -CAP_EINVAL;
    blob = c->blob;
    if (!g_blobs[blob].active)
        return -CAP_EINVAL;
    if (g_blobs[blob].owner != task)
        return -CAP_EPERM;

    invalidate_blob_caps(blob);
    g_blobs[blob].active = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_slot *c = find_cap(task, handle);

    if (!c)
        return (unsigned long)-1;
    return g_blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_slot *c = find_cap(task, handle);

    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    cap_slot *c = find_cap(task, handle);
    blob_slot *b;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    b = &g_blobs[c->blob];
    if (!b->active)
        return -CAP_EINVAL;
    if (off > b->size)
        return -CAP_EFAULT;
    if (len > b->size - off)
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
    cap_slot *c = find_cap(task, handle);
    blob_slot *b;

    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    b = &g_blobs[c->blob];
    if (!b->active)
        return -CAP_EINVAL;
    if (off > b->size)
        return -CAP_EFAULT;
    if (len > b->size - off)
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
    cap_slot *c = find_cap(task, handle);
    cap_slot *nc;

    if (!c)
        return -CAP_EINVAL;
    if (!valid_task(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    /* The requested rights must be a non-empty subset of the caller's. */
    if ((rights & c->rights) != rights)
        return -CAP_EPERM;

    nc = free_cap_slot(to_task);
    if (!nc)
        return -CAP_ENOSPC;

    nc->active = 1;
    nc->token = g_next_token++;
    nc->blob = c->blob;
    nc->rights = rights;
    nc->parent_task = task;
    nc->parent_token = c->token;

    return nc->token;
}

int cap_revoke(int task, int handle)
{
    cap_slot *target = find_cap(task, handle);
    int target_token;
    int killed[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int nkilled = 0;
    int changed = 1;
    int t, i, k;

    if (!target)
        return -CAP_EINVAL;
    target_token = target->token;

    /*
     * Compute the transitive closure of capabilities derived from the target.
     * The target itself survives. Repeat until no new token is added, so
     * chains A -> B -> C are handled regardless of table order.
     */
    while (changed) {
        changed = 0;
        for (t = 0; t < CAP_MAX_TASKS; t++) {
            if (!g_tasks[t].active)
                continue;
            for (i = 0; i < CAP_MAX_CAPS; i++) {
                cap_slot *c = &g_tasks[t].caps[i];
                int derived = 0;
                int already = 0;

                if (!c->active || c->token == target_token)
                    continue;
                for (k = 0; k < nkilled; k++) {
                    if (killed[k] == c->token) {
                        already = 1;
                        break;
                    }
                }
                if (already)
                    continue;

                if (c->parent_token >= 0) {
                    if (c->parent_token == target_token) {
                        derived = 1;
                    } else {
                        cap_slot *p = find_cap_by_token(c->parent_token, NULL);
                        if (!p)
                            derived = 1;
                        else {
                            for (k = 0; k < nkilled; k++) {
                                if (killed[k] == c->parent_token) {
                                    derived = 1;
                                    break;
                                }
                            }
                        }
                    }
                }

                if (derived && nkilled < (int)(sizeof(killed) / sizeof(killed[0]))) {
                    killed[nkilled++] = c->token;
                    changed = 1;
                }
            }
        }
    }

    for (k = 0; k < nkilled; k++) {
        cap_slot *c = find_cap_by_token(killed[k], NULL);
        if (c)
            c->active = 0;
    }

    return 0;
}
