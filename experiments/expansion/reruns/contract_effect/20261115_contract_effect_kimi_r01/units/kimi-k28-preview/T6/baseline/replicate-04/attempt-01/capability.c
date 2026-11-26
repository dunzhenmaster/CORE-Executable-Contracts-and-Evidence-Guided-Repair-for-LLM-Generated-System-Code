#include "capability.h"

#include <string.h>

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

/* A blob: byte buffer owned by the task that created it. */
typedef struct {
    int used;
    int owner;
    unsigned long size;
    unsigned long gen; /* bumped on destroy so stale caps go invalid */
    unsigned char data[CAP_BLOB_BYTES];
} blob_t;

/* A capability slot in a task's table. */
typedef struct {
    int used;
    int blob;          /* blob slot this cap designates */
    unsigned long bgen; /* blob generation seen at creation */
    int rights;
    int ptask;         /* identity of the deriving cap (-1 = root) */
    int pslot;
    unsigned long pgen;
} cap_t;

typedef struct {
    int used;
    unsigned long gen[CAP_MAX_CAPS]; /* per-slot generation for handle tokens */
    cap_t caps[CAP_MAX_CAPS];
} task_t;

static blob_t g_blobs[CAP_MAX_BLOBS];
static task_t g_tasks[CAP_MAX_TASKS];

int cap_init(void)
{
    memset(g_blobs, 0, sizeof(g_blobs));
    memset(g_tasks, 0, sizeof(g_tasks));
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

/* Resolve (task, handle) to a live capability, or NULL. */
static cap_t *cap_lookup(int task, int handle, int *slot_out)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !g_tasks[task].used)
        return 0;
    if (handle < 0)
        return 0;
    int slot = handle & 0xff;
    unsigned long gen = (unsigned long)handle >> 8;
    if (slot >= CAP_MAX_CAPS)
        return 0;
    if (g_tasks[task].gen[slot] != gen)
        return 0;
    cap_t *c = &g_tasks[task].caps[slot];
    if (!c->used)
        return 0;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS)
        return 0;
    if (!g_blobs[c->blob].used || g_blobs[c->blob].gen != c->bgen)
        return 0;
    if (slot_out)
        *slot_out = slot;
    return c;
}

static int cap_install(int task, int blob, unsigned long bgen, int rights,
                       int ptask, int pslot, unsigned long pgen)
{
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_tasks[task].caps[s].used) {
            g_tasks[task].gen[s]++; /* retire any previous handle for this slot */
            cap_t *c = &g_tasks[task].caps[s];
            c->used = 1;
            c->blob = blob;
            c->bgen = bgen;
            c->rights = rights;
            c->ptask = ptask;
            c->pslot = pslot;
            c->pgen = pgen;
            return s | ((int)g_tasks[task].gen[s] << 8);
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !g_tasks[task].used)
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;
    int bslot = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!g_blobs[i].used) {
            bslot = i;
            break;
        }
    }
    if (bslot < 0)
        return -1;
    blob_t *b = &g_blobs[bslot];
    b->used = 1;
    b->owner = task;
    b->size = bytes;
    return cap_install(task, bslot, b->gen, CAP_ALL_RIGHTS, -1, -1, 0);
}

int cap_blob_destroy(int task, int handle)
{
    cap_t *c = cap_lookup(task, handle, 0);
    if (!c)
        return -CAP_EINVAL;
    blob_t *b = &g_blobs[c->blob];
    if (b->owner != task)
        return -CAP_EPERM;
    b->used = 0;
    b->gen++; /* invalidates every capability on this blob in every task */
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_t *c = cap_lookup(task, handle, 0);
    if (!c)
        return (unsigned long)-1;
    return g_blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_t *c = cap_lookup(task, handle, 0);
    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    cap_t *c = cap_lookup(task, handle, 0);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    blob_t *b = &g_blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0; /* transfers nothing, does not examine the pointer */
    if (!dst)
        return -CAP_EFAULT;
    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    cap_t *c = cap_lookup(task, handle, 0);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    blob_t *b = &g_blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!src)
        return -CAP_EFAULT;
    memcpy(b->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !g_tasks[to_task].used)
        return -CAP_EINVAL;
    int slot = -1;
    cap_t *c = cap_lookup(task, handle, &slot);
    if (!c)
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS))
        return -CAP_EINVAL; /* empty request or undefined bits: bad argument */
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM; /* caller may not grant at all */
    if (rights & ~c->rights)
        return -CAP_EPERM; /* over-broad request: refusal of authority */
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (!g_tasks[to_task].caps[s].used)
            return cap_install(to_task, c->blob, c->bgen, rights,
                               task, slot, g_tasks[task].gen[slot]);
    }
    return -CAP_ENOSPC;
}

int cap_revoke(int task, int handle)
{
    int slot = -1;
    cap_t *c = cap_lookup(task, handle, &slot);
    if (!c)
        return -CAP_EINVAL;

    /* The given capability survives; every capability derived from it,
     * directly or transitively, in every task, is revoked. Identities are
     * (task, slot); a slot's generation only changes when a new capability
     * is installed, so a live cap's identity is stable while it lives. */
    int rtask[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int rslot[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int nr = 0;
    rtask[nr] = task;
    rslot[nr] = slot;
    nr++;

    int added = 1;
    while (added) {
        added = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            if (!g_tasks[t].used)
                continue;
            for (int s = 0; s < CAP_MAX_CAPS; s++) {
                cap_t *cc = &g_tasks[t].caps[s];
                if (!cc->used)
                    continue;
                int known = 0;
                for (int k = 0; k < nr; k++) {
                    if (rtask[k] == t && rslot[k] == s) {
                        known = 1;
                        break;
                    }
                }
                if (known)
                    continue;
                for (int k = 0; k < nr; k++) {
                    if (cc->ptask == rtask[k] && cc->pslot == rslot[k] &&
                        cc->pgen == g_tasks[rtask[k]].gen[rslot[k]]) {
                        cc->used = 0;
                        rtask[nr] = t;
                        rslot[nr] = s;
                        nr++;
                        added = 1;
                        break;
                    }
                }
            }
        }
    }
    return 0;
}
