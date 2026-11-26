#include "capability.h"
#include <limits.h>

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

struct capability {
    int live;
    int token;
    int blob;
    int rights;
    int parent;
};

struct blob {
    int live;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static int tasks[CAP_MAX_TASKS];
static struct capability caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static struct blob blobs[CAP_MAX_BLOBS];
/* Never reset or wrap the token counter, including across cap_init(). */
static unsigned long next_token;

static int valid_task(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task];
}

static struct capability *lookup(int task, int handle)
{
    int i;
    if (!valid_task(task) || handle < 0)
        return NULL;
    for (i = 0; i < CAP_MAX_CAPS; ++i) {
        if (caps[task][i].live && caps[task][i].token == handle)
            return &caps[task][i];
    }
    return NULL;
}

static int free_cap(int task)
{
    int i;
    for (i = 0; i < CAP_MAX_CAPS; ++i)
        if (!caps[task][i].live)
            return i;
    return -1;
}

static int install(int task, int slot, int blob, int rights, int parent)
{
    struct capability *c = &caps[task][slot];
    int token = (int)next_token++;
    c->token = token;
    c->blob = blob;
    c->rights = rights;
    c->parent = parent;
    c->live = 1;
    return token;
}

int cap_init(void)
{
    int t, s, b;
    for (t = 0; t < CAP_MAX_TASKS; ++t) {
        tasks[t] = 0;
        for (s = 0; s < CAP_MAX_CAPS; ++s)
            caps[t][s].live = 0;
    }
    for (b = 0; b < CAP_MAX_BLOBS; ++b)
        blobs[b].live = 0;
    return 0;
}

int cap_task_create(void)
{
    int t;
    for (t = 0; t < CAP_MAX_TASKS; ++t) {
        if (!tasks[t]) {
            tasks[t] = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int slot, b;
    if (!valid_task(task) || bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;
    slot = free_cap(task);
    if (slot < 0 || next_token > (unsigned long)INT_MAX)
        return -1;
    for (b = 0; b < CAP_MAX_BLOBS; ++b)
        if (!blobs[b].live)
            break;
    if (b == CAP_MAX_BLOBS)
        return -1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    blobs[b].live = 1;
    return install(task, slot, b, ALL_RIGHTS, -1);
}

int cap_blob_destroy(int task, int handle)
{
    struct capability *c = lookup(task, handle);
    int b, t, s;
    if (c == NULL)
        return -CAP_EINVAL;
    b = c->blob;
    if (blobs[b].owner != task)
        return -CAP_EPERM;
    for (t = 0; t < CAP_MAX_TASKS; ++t)
        for (s = 0; s < CAP_MAX_CAPS; ++s)
            if (caps[t][s].live && caps[t][s].blob == b)
                caps[t][s].live = 0;
    blobs[b].live = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct capability *c = lookup(task, handle);
    return c == NULL ? (unsigned long)-1 : blobs[c->blob].size;
}

int cap_rights(int task, int handle)
{
    struct capability *c = lookup(task, handle);
    return c == NULL ? -1 : c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    struct capability *c = lookup(task, handle);
    struct blob *b;
    unsigned char *out = dst;
    unsigned long i;
    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    b = &blobs[c->blob];
    /* Subtract only after checking off to avoid unsigned overflow. */
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;
    for (i = 0; i < len; ++i)
        out[i] = b->data[off + i];
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    struct capability *c = lookup(task, handle);
    struct blob *b;
    const unsigned char *in = src;
    unsigned long i;
    if (c == NULL)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    b = &blobs[c->blob];
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;
    for (i = 0; i < len; ++i)
        b->data[off + i] = in[i];
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct capability *c = lookup(task, handle);
    int slot;
    if (c == NULL || !valid_task(to_task) || rights == 0 ||
        (rights & ~ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT) || (rights & ~c->rights) != 0)
        return -CAP_EPERM;
    slot = free_cap(to_task);
    if (slot < 0 || next_token > (unsigned long)INT_MAX)
        return -CAP_ENOSPC;
    return install(to_task, slot, c->blob, rights, c->token);
}

int cap_revoke(int task, int handle)
{
    struct capability *root = lookup(task, handle);
    int marked[CAP_MAX_TASKS][CAP_MAX_CAPS] = {{0}};
    int t, s, pt, ps, changed;
    if (root == NULL)
        return -CAP_EINVAL;
    /* Compute the complete descendant closure before freeing any slots. */
    do {
        changed = 0;
        for (t = 0; t < CAP_MAX_TASKS; ++t) {
            for (s = 0; s < CAP_MAX_CAPS; ++s) {
                struct capability *c = &caps[t][s];
                int descendant;
                if (!c->live || marked[t][s] || c == root)
                    continue;
                descendant = c->parent == root->token;
                for (pt = 0; pt < CAP_MAX_TASKS && !descendant; ++pt)
                    for (ps = 0; ps < CAP_MAX_CAPS; ++ps)
                        if (marked[pt][ps] &&
                            c->parent == caps[pt][ps].token) {
                            descendant = 1;
                            break;
                        }
                if (descendant) {
                    marked[t][s] = 1;
                    changed = 1;
                }
            }
        }
    } while (changed);
    for (t = 0; t < CAP_MAX_TASKS; ++t)
        for (s = 0; s < CAP_MAX_CAPS; ++s)
            if (marked[t][s])
                caps[t][s].live = 0;
    return 0;
}
