#include "capability.h"

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

typedef struct {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} cap_blob_t;

typedef struct {
    int valid;
    int serial;          /* globally unique handle token; never reused */
    int blob;            /* blob index */
    int rights;
    int has_parent;
    int parent_task;
    int parent_slot;
    int parent_serial;
} cap_entry_t;

static int task_count;
static int next_serial;     /* monotonic across cap_init, so old handles never revive */
static cap_blob_t blob_table[CAP_MAX_BLOBS];
static cap_entry_t cap_table[CAP_MAX_TASKS][CAP_MAX_CAPS];

int cap_init(void)
{
    int t, s;

    task_count = 0;
    for (s = 0; s < CAP_MAX_BLOBS; s++) {
        blob_table[s].used = 0;
        blob_table[s].owner = -1;
        blob_table[s].size = 0;
        for (t = 0; t < CAP_BLOB_BYTES; t++)
            blob_table[s].data[t] = 0;
    }
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            cap_table[t][s].valid = 0;
            cap_table[t][s].serial = -1;
            cap_table[t][s].blob = -1;
            cap_table[t][s].rights = 0;
            cap_table[t][s].has_parent = 0;
            cap_table[t][s].parent_task = -1;
            cap_table[t][s].parent_slot = -1;
            cap_table[t][s].parent_serial = -1;
        }
    }
    return 0;
}

int cap_task_create(void)
{
    if (task_count >= CAP_MAX_TASKS)
        return -1;
    return task_count++;
}

static cap_entry_t *cap_lookup(int task, int handle)
{
    int s;

    if (task < 0 || task >= task_count || handle < 0)
        return NULL;
    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (cap_table[task][s].valid && cap_table[task][s].serial == handle)
            return &cap_table[task][s];
    }
    return NULL;
}

static int cap_slot_of(int task, const cap_entry_t *entry)
{
    return (int)(entry - &cap_table[task][0]);
}

static int cap_is_descendant(int task, int slot,
                             int root_task, int root_slot)
{
    const cap_entry_t *cur = &cap_table[task][slot];
    int guard = 0;

    while (cur->has_parent) {
        int pt, ps, pser;

        if (guard++ > (CAP_MAX_TASKS * CAP_MAX_CAPS))
            return 0;
        pt = cur->parent_task;
        ps = cur->parent_slot;
        pser = cur->parent_serial;
        if (pt < 0 || pt >= CAP_MAX_TASKS || ps < 0 || ps >= CAP_MAX_CAPS)
            return 0;
        if (cap_table[pt][ps].serial != pser)
            return 0;        /* parent slot was reused: chain is stale */
        if (pt == root_task && ps == root_slot)
            return 1;
        cur = &cap_table[pt][ps];
    }
    return 0;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b = -1, s = -1, i;

    if (task < 0 || task >= task_count)
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blob_table[i].used) {
            b = i;
            break;
        }
    }
    if (b < 0)
        return -1;

    for (i = 0; i < CAP_MAX_CAPS; i++) {
        if (!cap_table[task][i].valid) {
            s = i;
            break;
        }
    }
    if (s < 0)
        return -1;

    blob_table[b].used = 1;
    blob_table[b].owner = task;
    blob_table[b].size = bytes;
    for (i = 0; i < CAP_BLOB_BYTES; i++)
        blob_table[b].data[i] = 0;

    cap_table[task][s].valid = 1;
    cap_table[task][s].serial = next_serial++;
    cap_table[task][s].blob = b;
    cap_table[task][s].rights = CAP_ALL_RIGHTS;
    cap_table[task][s].has_parent = 0;
    cap_table[task][s].parent_task = -1;
    cap_table[task][s].parent_slot = -1;
    cap_table[task][s].parent_serial = -1;

    return cap_table[task][s].serial;
}

int cap_blob_destroy(int task, int handle)
{
    cap_entry_t *c = cap_lookup(task, handle);
    int b, t, s;

    if (c == NULL)
        return -CAP_EINVAL;
    b = c->blob;
    if (blob_table[b].owner != task)
        return -CAP_EPERM;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (cap_table[t][s].valid && cap_table[t][s].blob == b)
                cap_table[t][s].valid = 0;
        }
    }
    blob_table[b].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_entry_t *c = cap_lookup(task, handle);

    if (c == NULL)
        return (unsigned long)-1;
    return blob_table[c->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_entry_t *c = cap_lookup(task, handle);

    if (c == NULL)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    cap_entry_t *c = cap_lookup(task, handle);
    unsigned long size, i;
    unsigned char *out = (unsigned char *)dst;

    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    size = blob_table[c->blob].size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    for (i = 0; i < len; i++)
        out[i] = blob_table[c->blob].data[off + i];
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    cap_entry_t *c = cap_lookup(task, handle);
    unsigned long size, i;
    const unsigned char *in = (const unsigned char *)src;

    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    size = blob_table[c->blob].size;
    if (off > size || len > size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    for (i = 0; i < len; i++)
        blob_table[c->blob].data[off + i] = in[i];
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_entry_t *c = cap_lookup(task, handle);
    cap_entry_t *n;
    int s;

    if (c == NULL)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= task_count)
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (!cap_table[to_task][s].valid)
            break;
    }
    if (s >= CAP_MAX_CAPS)
        return -CAP_ENOSPC;

    n = &cap_table[to_task][s];
    n->valid = 1;
    n->serial = next_serial++;
    n->blob = c->blob;
    n->rights = rights;
    n->has_parent = 1;
    n->parent_task = task;
    n->parent_slot = cap_slot_of(task, c);
    n->parent_serial = c->serial;
    return n->serial;
}

int cap_revoke(int task, int handle)
{
    cap_entry_t *root = cap_lookup(task, handle);
    int descendant[CAP_MAX_TASKS][CAP_MAX_CAPS];
    int root_slot, t, s;

    if (root == NULL)
        return -CAP_EINVAL;
    root_slot = cap_slot_of(task, root);

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            descendant[t][s] = 0;
            if (!cap_table[t][s].valid)
                continue;
            if (t == task && s == root_slot)
                continue;
            descendant[t][s] =
                cap_is_descendant(t, s, task, root_slot);
        }
    }
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (descendant[t][s])
                cap_table[t][s].valid = 0;
        }
    }
    return 0;
}
