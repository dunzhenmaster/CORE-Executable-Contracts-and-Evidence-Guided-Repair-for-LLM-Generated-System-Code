#include "capability.h"

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

/*
 * Fixed-table implementation of the capability-based object manager.
 *
 * Handles are opaque tokens: each capability slot stores a globally unique,
 * monotonically increasing serial number that is handed out as the handle.
 * Serials are never reused, so an invalidated handle stays invalid forever
 * (even after its slot is recycled), and no two tasks can ever observe the
 * same handle value (so passing one task's handle to another task can never
 * alias that task's own capability).
 *
 * Derivation is recorded as (parent_task, parent_serial) in each granted
 * capability. cap_revoke() computes the transitive closure of derivations
 * with a fixpoint scan and then invalidates everything in the closure except
 * the capability the call was made on.
 */

typedef struct {
    int used;
    unsigned long serial;   /* globally unique handle value, never reused */
    int blob;               /* index into the blob table */
    int rights;             /* CAP_READ | CAP_WRITE | CAP_GRANT subset */
    int parent_task;        /* -1 for a root capability (blob creator) */
    unsigned long parent_serial;
} cap_slot_t;

static cap_slot_t g_caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static int g_task_used[CAP_MAX_TASKS];
static int g_blob_used[CAP_MAX_BLOBS];
static int g_blob_owner[CAP_MAX_BLOBS];
static unsigned long g_blob_size[CAP_MAX_BLOBS];
static unsigned char g_blob_data[CAP_MAX_BLOBS][CAP_BLOB_BYTES];
static unsigned long g_next_serial;

int cap_init(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        g_task_used[t] = 0;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            g_caps[t][s].used = 0;
            g_caps[t][s].serial = 0;
            g_caps[t][s].blob = -1;
            g_caps[t][s].rights = 0;
            g_caps[t][s].parent_task = -1;
            g_caps[t][s].parent_serial = 0;
        }
    }
    for (int b = 0; b < CAP_MAX_BLOBS; b++) {
        g_blob_used[b] = 0;
        g_blob_owner[b] = -1;
        g_blob_size[b] = 0;
    }
    g_next_serial = 1;
    return 0;
}

static cap_slot_t *cap_lookup(int task, int handle)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !g_task_used[task])
        return 0;
    if (handle < 0)
        return 0;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (g_caps[task][s].used && g_caps[task][s].serial == (unsigned long)handle)
            return &g_caps[task][s];
    }
    return 0;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_task_used[t]) {
            g_task_used[t] = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !g_task_used[task])
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    int bslot = -1;
    for (int b = 0; b < CAP_MAX_BLOBS; b++) {
        if (!g_blob_used[b]) {
            bslot = b;
            break;
        }
    }
    if (bslot < 0)
        return -1;

    int cslot = -1;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_caps[task][s].used) {
            cslot = s;
            break;
        }
    }
    if (cslot < 0)
        return -1;

    g_blob_used[bslot] = 1;
    g_blob_owner[bslot] = task;
    g_blob_size[bslot] = bytes;

    cap_slot_t *c = &g_caps[task][cslot];
    c->used = 1;
    c->serial = g_next_serial++;
    c->blob = bslot;
    c->rights = CAP_ALL_RIGHTS;
    c->parent_task = -1;
    c->parent_serial = 0;
    return (int)c->serial;
}

int cap_blob_destroy(int task, int handle)
{
    cap_slot_t *c = cap_lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (g_blob_owner[c->blob] != task)
        return -CAP_EPERM;

    int b = c->blob;
    /* Invalidate every capability on this blob in every task (incl. ours). */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            if (g_caps[t][s].used && g_caps[t][s].blob == b)
                g_caps[t][s].used = 0;
        }
    }
    g_blob_used[b] = 0;
    g_blob_owner[b] = -1;
    g_blob_size[b] = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_slot_t *c = cap_lookup(task, handle);
    if (!c)
        return (unsigned long)-1;
    return g_blob_size[c->blob];
}

int cap_rights(int task, int handle)
{
    cap_slot_t *c = cap_lookup(task, handle);
    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    cap_slot_t *c = cap_lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    unsigned long size = g_blob_size[c->blob];
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!dst)
        return -CAP_EFAULT;

    unsigned char *d = (unsigned char *)dst;
    for (unsigned long i = 0; i < len; i++)
        d[i] = g_blob_data[c->blob][off + i];
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    cap_slot_t *c = cap_lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    unsigned long size = g_blob_size[c->blob];
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!src)
        return -CAP_EFAULT;

    const unsigned char *s = (const unsigned char *)src;
    for (unsigned long i = 0; i < len; i++)
        g_blob_data[c->blob][off + i] = s[i];
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_slot_t *c = cap_lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !g_task_used[to_task])
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    int cslot = -1;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_caps[to_task][s].used) {
            cslot = s;
            break;
        }
    }
    if (cslot < 0)
        return -CAP_ENOSPC;

    cap_slot_t *n = &g_caps[to_task][cslot];
    n->used = 1;
    n->serial = g_next_serial++;
    n->blob = c->blob;
    n->rights = rights;
    n->parent_task = task;
    n->parent_serial = c->serial;
    return (int)n->serial;
}

int cap_revoke(int task, int handle)
{
    cap_slot_t *c = cap_lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;

    /* Fixpoint closure: identities (task, serial) derived from this cap. */
    int rt[CAP_MAX_TASKS * CAP_MAX_CAPS];
    unsigned long rs[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int rn = 0;
    rt[rn] = task;
    rs[rn] = c->serial;
    rn++;

    int changed = 1;
    while (changed) {
        changed = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            for (int s = 0; s < CAP_MAX_CAPS; s++) {
                cap_slot_t *x = &g_caps[t][s];
                int in_set = 0;
                if (!x->used || x->parent_task < 0)
                    continue;
                for (int i = 0; i < rn; i++) {
                    if (rt[i] == t && rs[i] == x->serial) {
                        in_set = 1;
                        break;
                    }
                }
                if (in_set)
                    continue;
                for (int i = 0; i < rn; i++) {
                    if (rt[i] == x->parent_task && rs[i] == x->parent_serial) {
                        rt[rn] = t;
                        rs[rn] = x->serial;
                        rn++;
                        changed = 1;
                        break;
                    }
                }
            }
        }
    }

    /* Everything in the closure except the capability itself is revoked. */
    for (int i = 1; i < rn; i++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            if (g_caps[rt[i]][s].used && g_caps[rt[i]][s].serial == rs[i])
                g_caps[rt[i]][s].used = 0;
        }
    }
    return 0;
}
