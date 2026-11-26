#include "capability.h"

#include <limits.h>
#include <string.h>

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
/* Never wrap a generation or set the sign bit of a public handle. A slot
 * whose token space is exhausted is retired, including across cap_init(). */
#define MAX_GEN (INT_MAX >> 6)

typedef struct {
    int used;          /* 1 when the slot holds a live capability */
    int blob;          /* blob index, or -1 when free */
    int rights;
    int gen;           /* incarnation counter; keeps stale handles unusable */
    int parent_task;   /* capability this one was derived from, -1 for a root */
    int parent_slot;
} Cap;

typedef struct {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} Blob;

static int task_used[CAP_MAX_TASKS];
static Cap caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static Blob blobs[CAP_MAX_BLOBS];

int cap_init(void)
{
    int t, s, b;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        task_used[t] = 0;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            caps[t][s].used = 0;
            caps[t][s].blob = -1;
            caps[t][s].rights = 0;
            caps[t][s].parent_task = -1;
            caps[t][s].parent_slot = -1;
            /* gen is deliberately preserved so handles stay dead across resets */
        }
    }
    for (b = 0; b < CAP_MAX_BLOBS; b++)
        blobs[b].used = 0;
    return 0;
}

int cap_task_create(void)
{
    int t, s;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (task_used[t])
            continue;
        task_used[t] = 1;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            caps[t][s].used = 0;
            caps[t][s].blob = -1;
            caps[t][s].rights = 0;
            caps[t][s].parent_task = -1;
            caps[t][s].parent_slot = -1;
        }
        return t;
    }
    return -1;
}

/* Decode a handle and return the capability it names, or NULL. */
static Cap *lookup(int task, int handle, int *slot_out)
{
    unsigned int h, gen;
    int t, s;

    if (handle < 0 || task < 0 || task >= CAP_MAX_TASKS)
        return NULL;
    h = (unsigned int)handle;
    s = (int)(h & 7u);
    t = (int)((h >> 3) & 7u);
    gen = h >> 6;
    if (t != task || t >= CAP_MAX_TASKS || s >= CAP_MAX_CAPS || !task_used[t])
        return NULL;
    if (!caps[t][s].used || caps[t][s].gen != (int)gen)
        return NULL;
    if (slot_out)
        *slot_out = s;
    return &caps[t][s];
}

static int pack(int task, int slot, int gen)
{
    return (int)(((unsigned int)gen << 6) | ((unsigned int)task << 3) |
                 (unsigned int)slot);
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b, s, t;
    Cap *c;

    if (task < 0 || task >= CAP_MAX_TASKS || !task_used[task])
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;
    b = -1;
    for (t = 0; t < CAP_MAX_BLOBS; t++)
        if (!blobs[t].used) {
            b = t;
            break;
        }
    if (b < 0)
        return -1;
    s = -1;
    for (t = 0; t < CAP_MAX_CAPS; t++)
        if (!caps[task][t].used && caps[task][t].gen < MAX_GEN) {
            s = t;
            break;
        }
    if (s < 0)
        return -1;
    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    c = &caps[task][s];
    c->used = 1;
    c->blob = b;
    c->rights = ALL_RIGHTS;
    c->parent_task = -1;
    c->parent_slot = -1;
    c->gen++;
    return pack(task, s, c->gen);
}

int cap_blob_destroy(int task, int handle)
{
    Cap *e;
    int b, t, s;

    e = lookup(task, handle, NULL);
    if (!e)
        return -CAP_EINVAL;
    b = e->blob;
    if (blobs[b].owner != task)
        return -CAP_EPERM;
    blobs[b].used = 0;
    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (s = 0; s < CAP_MAX_CAPS; s++)
            if (caps[t][s].used && caps[t][s].blob == b) {
                caps[t][s].used = 0;
                caps[t][s].blob = -1;
                caps[t][s].rights = 0;
                caps[t][s].parent_task = -1;
                caps[t][s].parent_slot = -1;
                /* used == 0 invalidates this incarnation; allocation advances gen. */
            }
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    Cap *e = lookup(task, handle, NULL);

    if (!e)
        return (unsigned long)-1;
    return blobs[e->blob].size;
}

int cap_rights(int task, int handle)
{
    Cap *e = lookup(task, handle, NULL);

    if (!e)
        return -1;
    return e->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    Cap *e = lookup(task, handle, NULL);
    Blob *b;

    if (!e)
        return -CAP_EINVAL;
    if (!(e->rights & CAP_READ))
        return -CAP_EPERM;
    b = &blobs[e->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;
    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    Cap *e = lookup(task, handle, NULL);
    Blob *b;

    if (!e)
        return -CAP_EINVAL;
    if (!(e->rights & CAP_WRITE))
        return -CAP_EPERM;
    b = &blobs[e->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;
    memcpy(b->data + off, src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    Cap *e, *n;
    int parent_slot, s;

    e = lookup(task, handle, &parent_slot);
    if (!e)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !task_used[to_task])
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(e->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~e->rights) != 0)
        return -CAP_EPERM;
    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (!caps[to_task][s].used && caps[to_task][s].gen < MAX_GEN)
            break;
    if (s == CAP_MAX_CAPS)
        return -CAP_ENOSPC;
    n = &caps[to_task][s];
    n->used = 1;
    n->blob = e->blob;
    n->rights = rights;
    n->parent_task = task;
    n->parent_slot = parent_slot;
    n->gen++;
    return pack(to_task, s, n->gen);
}

int cap_revoke(int task, int handle)
{
    int marked[CAP_MAX_TASKS][CAP_MAX_CAPS] = { { 0 } };
    int qt[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int qs[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int head = 0, qn = 0;
    int slot, t, s;

    if (!lookup(task, handle, &slot))
        return -CAP_EINVAL;
    qt[qn] = task;
    qs[qn] = slot;
    qn++;
    while (head < qn) {
        int pt = qt[head];
        int ps = qs[head];

        head++;
        for (t = 0; t < CAP_MAX_TASKS && qn < CAP_MAX_TASKS * CAP_MAX_CAPS; t++)
            for (s = 0; s < CAP_MAX_CAPS && qn < CAP_MAX_TASKS * CAP_MAX_CAPS; s++)
                if (caps[t][s].used && !marked[t][s] &&
                    caps[t][s].parent_task == pt &&
                    caps[t][s].parent_slot == ps) {
                    marked[t][s] = 1;
                    qt[qn] = t;
                    qs[qn] = s;
                    qn++;
                }
    }
    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (s = 0; s < CAP_MAX_CAPS; s++)
            if (marked[t][s]) {
                caps[t][s].used = 0;
                caps[t][s].blob = -1;
                caps[t][s].rights = 0;
                caps[t][s].parent_task = -1;
                caps[t][s].parent_slot = -1;
                /* used == 0 invalidates this incarnation; allocation advances gen. */
            }
    return 0;
}
