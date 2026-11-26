#include "capability.h"
#include <limits.h>

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define TOTAL_CAPS (CAP_MAX_TASKS * CAP_MAX_CAPS)

struct capability {
    int live;
    int token;
    int blob;
    int rights;
    int parent; /* Flattened capability slot, or -1 for a root. */
};

struct task_state {
    int live;
    struct capability caps[CAP_MAX_CAPS];
};

struct blob_state {
    int live;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct task_state tasks[CAP_MAX_TASKS];
static struct blob_state blobs[CAP_MAX_BLOBS];
/* Never recycle tokens, even across cap_init. Stop rather than wrap. */
static unsigned int next_token;
static int tokens_exhausted;

static int valid_task(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task].live;
}

static struct capability *slot_at(int slot)
{
    return &tasks[slot / CAP_MAX_CAPS].caps[slot % CAP_MAX_CAPS];
}

static struct capability *lookup(int task, int handle)
{
    int i;
    if (!valid_task(task) || handle < 0)
        return NULL;
    for (i = 0; i < CAP_MAX_CAPS; ++i) {
        struct capability *cap = &tasks[task].caps[i];
        if (cap->live && cap->token == handle)
            return cap;
    }
    return NULL;
}

static int free_slot(int task)
{
    int i;
    for (i = 0; i < CAP_MAX_CAPS; ++i)
        if (!tasks[task].caps[i].live)
            return i;
    return -1;
}

static int take_token(void)
{
    int token;
    if (tokens_exhausted)
        return -1;
    token = (int)next_token;
    if (next_token == (unsigned int)INT_MAX)
        tokens_exhausted = 1;
    else
        ++next_token;
    return token;
}

int cap_init(void)
{
    int i;
    for (i = 0; i < CAP_MAX_TASKS; ++i)
        tasks[i] = (struct task_state){0};
    for (i = 0; i < CAP_MAX_BLOBS; ++i)
        blobs[i] = (struct blob_state){0};
    return 0;
}

int cap_task_create(void)
{
    int i;
    for (i = 0; i < CAP_MAX_TASKS; ++i) {
        if (!tasks[i].live) {
            tasks[i].live = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int slot, blob, token;
    if (!valid_task(task) || bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;
    slot = free_slot(task);
    if (slot < 0)
        return -1;
    for (blob = 0; blob < CAP_MAX_BLOBS; ++blob)
        if (!blobs[blob].live)
            break;
    if (blob == CAP_MAX_BLOBS)
        return -1;
    token = take_token();
    if (token < 0)
        return -1;
    blobs[blob].live = 1;
    blobs[blob].owner = task;
    blobs[blob].size = bytes;
    tasks[task].caps[slot] = (struct capability){
        1, token, blob, ALL_RIGHTS, -1
    };
    return token;
}

int cap_blob_destroy(int task, int handle)
{
    struct capability *cap = lookup(task, handle);
    int blob, i;
    if (cap == NULL)
        return -CAP_EINVAL;
    blob = cap->blob;
    if (blobs[blob].owner != task)
        return -CAP_EPERM;
    for (i = 0; i < TOTAL_CAPS; ++i) {
        struct capability *other = slot_at(i);
        if (other->live && other->blob == blob)
            other->live = 0;
    }
    blobs[blob].live = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct capability *cap = lookup(task, handle);
    return cap == NULL ? (unsigned long)-1 : blobs[cap->blob].size;
}

int cap_rights(int task, int handle)
{
    struct capability *cap = lookup(task, handle);
    return cap == NULL ? -1 : cap->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    struct capability *cap = lookup(task, handle);
    struct blob_state *blob;
    unsigned char *out = dst;
    unsigned long i;
    if (cap == NULL)
        return -CAP_EINVAL;
    if (!(cap->rights & CAP_READ))
        return -CAP_EPERM;
    blob = &blobs[cap->blob];
    /* Subtraction after checking off avoids overflow in off + len. */
    if (off > blob->size || len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;
    for (i = 0; i < len; ++i)
        out[i] = blob->data[off + i];
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    struct capability *cap = lookup(task, handle);
    struct blob_state *blob;
    const unsigned char *in = src;
    unsigned long i;
    if (cap == NULL)
        return -CAP_EINVAL;
    if (!(cap->rights & CAP_WRITE))
        return -CAP_EPERM;
    blob = &blobs[cap->blob];
    if (off > blob->size || len > blob->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;
    for (i = 0; i < len; ++i)
        blob->data[off + i] = in[i];
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct capability *cap = lookup(task, handle);
    int slot, token, parent;
    if (cap == NULL || !valid_task(to_task) || rights == 0 ||
        (rights & ~ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(cap->rights & CAP_GRANT) || (rights & ~cap->rights) != 0)
        return -CAP_EPERM;
    slot = free_slot(to_task);
    if (slot < 0)
        return -CAP_ENOSPC;
    token = take_token();
    if (token < 0)
        return -CAP_ENOSPC;
    parent = task * CAP_MAX_CAPS + (int)(cap - tasks[task].caps);
    tasks[to_task].caps[slot] = (struct capability){
        1, token, cap->blob, rights, parent
    };
    return token;
}

int cap_revoke(int task, int handle)
{
    struct capability *cap = lookup(task, handle);
    unsigned char descendants[TOTAL_CAPS] = {0};
    int root, changed, i;
    if (cap == NULL)
        return -CAP_EINVAL;
    root = task * CAP_MAX_CAPS + (int)(cap - tasks[task].caps);
    /* Mark the entire subtree before freeing any slots. A live child's parent
     * is always live: revocation and destruction invalidate whole subtrees. */
    do {
        changed = 0;
        for (i = 0; i < TOTAL_CAPS; ++i) {
            struct capability *other = slot_at(i);
            if (!other->live || i == root || descendants[i])
                continue;
            if (other->parent >= 0 &&
                (other->parent == root || descendants[other->parent])) {
                descendants[i] = 1;
                changed = 1;
            }
        }
    } while (changed);
    for (i = 0; i < TOTAL_CAPS; ++i)
        if (descendants[i])
            slot_at(i)->live = 0;
    return 0;
}
