#include "capability.h"

#include <string.h>

#define ALL_RIGHTS   (CAP_READ | CAP_WRITE | CAP_GRANT)

/*
 * A handle is an opaque token, not a raw slot index.  It encodes the owning
 * task, the slot inside that task's table and a per-slot generation counter,
 * so a handle is only ever accepted by the task that received it, and a handle
 * value from a released slot can never be revived by a later reuse of that
 * slot.
 */
#define H_SLOT_MASK   0x7u
#define H_TASK_MASK   0x7u
#define H_TASK_SHIFT  3
#define H_GEN_SHIFT   10
#define H_GEN_MASK    0x1fffffu

typedef struct {
    int      used;
    int      blob;
    unsigned rights;
    unsigned gen;
    int      p_task;      /* parent capability, -1 for a root capability */
    int      p_slot;
    unsigned p_gen;
} cap_entry_t;

typedef struct {
    int           used;
    int           owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_entry_t;

static blob_entry_t g_blob[CAP_MAX_BLOBS];
static cap_entry_t  g_cap[CAP_MAX_TASKS][CAP_MAX_CAPS];
static int          g_task[CAP_MAX_TASKS];
static unsigned     g_gen_next[CAP_MAX_TASKS][CAP_MAX_CAPS];

static unsigned next_gen(int task, int slot)
{
    unsigned gen = (g_gen_next[task][slot] + 1u) & H_GEN_MASK;
    if (gen == 0u)
        gen = 1u;
    g_gen_next[task][slot] = gen;
    return gen;
}

static int handle_make(int task, int slot, unsigned gen)
{
    return (int)((gen << H_GEN_SHIFT)
                 | ((unsigned)task << H_TASK_SHIFT)
                 | ((unsigned)slot & H_SLOT_MASK));
}

/* Resolve a handle for the given task; NULL means "bad handle". */
static cap_entry_t *cap_lookup(int task, int handle)
{
    if (task < 0 || task >= CAP_MAX_TASKS)
        return NULL;
    if (handle < 0)
        return NULL;

    unsigned h = (unsigned)handle;
    int slot  = (int)(h & H_SLOT_MASK);
    int owner = (int)((h >> H_TASK_SHIFT) & H_TASK_MASK);
    unsigned gen = h >> H_GEN_SHIFT;

    if (owner != task)
        return NULL;
    if (slot >= CAP_MAX_CAPS)
        return NULL;

    cap_entry_t *c = &g_cap[task][slot];
    if (!c->used)
        return NULL;
    if (c->gen != gen)
        return NULL;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS || !g_blob[c->blob].used)
        return NULL;
    return c;
}

static int cap_slot_of(int handle)
{
    return (int)((unsigned)handle & H_SLOT_MASK);
}

int cap_init(void)
{
    memset(g_blob, 0, sizeof g_blob);
    memset(g_cap, 0, sizeof g_cap);
    memset(g_task, 0, sizeof g_task);
    memset(g_gen_next, 0, sizeof g_gen_next);
    return 0;
}

int cap_task_create(void)
{
    for (int i = 0; i < CAP_MAX_TASKS; i++) {
        if (!g_task[i]) {
            g_task[i] = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (task < 0 || task >= CAP_MAX_TASKS)
        return -1;
    if (bytes == 0 || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    int bs = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!g_blob[i].used) { bs = i; break; }
    }
    if (bs < 0)
        return -1;

    int cs = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!g_cap[task][i].used) { cs = i; break; }
    }
    if (cs < 0)
        return -1;

    blob_entry_t *b = &g_blob[bs];
    b->used = 1;
    b->owner = task;
    b->size = bytes;
    memset(b->data, 0, sizeof b->data);

    cap_entry_t *c = &g_cap[task][cs];
    c->used = 1;
    c->blob = bs;
    c->rights = ALL_RIGHTS;
    c->gen = next_gen(task, cs);
    c->p_task = -1;
    c->p_slot = -1;
    c->p_gen = 0;

    return handle_make(task, cs, c->gen);
}

int cap_blob_destroy(int task, int handle)
{
    cap_entry_t *c = cap_lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;

    int bi = c->blob;
    if (g_blob[bi].owner != task)
        return -CAP_EPERM;

    g_blob[bi].used = 0;
    g_blob[bi].owner = -1;
    g_blob[bi].size = 0;

    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            cap_entry_t *d = &g_cap[t][s];
            if (!d->used || d->blob != bi)
                continue;
            d->used = 0;
            d->blob = -1;
            d->rights = 0;
            d->p_task = -1;
            d->p_slot = -1;
            d->p_gen = 0;
        }
    }
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_entry_t *c = cap_lookup(task, handle);
    if (!c)
        return (unsigned long)-1;
    return g_blob[c->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_entry_t *c = cap_lookup(task, handle);
    if (!c)
        return -1;
    return (int)c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    cap_entry_t *c = cap_lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if ((c->rights & CAP_READ) == 0)
        return -CAP_EPERM;

    blob_entry_t *b = &g_blob[c->blob];
    if (off > b->size)
        return -CAP_EFAULT;
    if (len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, b->data + off, len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    cap_entry_t *c = cap_lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if ((c->rights & CAP_WRITE) == 0)
        return -CAP_EPERM;

    blob_entry_t *b = &g_blob[c->blob];
    if (off > b->size)
        return -CAP_EFAULT;
    if (len > b->size - off)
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
    cap_entry_t *c = cap_lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS)
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if ((c->rights & CAP_GRANT) == 0)
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    int cs = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!g_cap[to_task][i].used) { cs = i; break; }
    }
    if (cs < 0)
        return -CAP_ENOSPC;

    int bi = c->blob;
    unsigned pgen = c->gen;
    int pslot = cap_slot_of(handle);

    cap_entry_t *n = &g_cap[to_task][cs];
    n->used = 1;
    n->blob = bi;
    n->rights = (unsigned)rights;
    n->gen = next_gen(to_task, cs);
    n->p_task = task;
    n->p_slot = pslot;
    n->p_gen = pgen;

    return handle_make(to_task, cs, n->gen);
}

static void collect_descendants(int pt, int ps, unsigned pg, int *out, int *count)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            cap_entry_t *c = &g_cap[t][s];
            if (!c->used)
                continue;
            if (c->p_task != pt || c->p_slot != ps || c->p_gen != pg)
                continue;
            out[(*count)++] = t * CAP_MAX_CAPS + s;
            collect_descendants(t, s, c->gen, out, count);
        }
    }
}

int cap_revoke(int task, int handle)
{
    cap_entry_t *c = cap_lookup(task, handle);
    if (!c)
        return -CAP_EINVAL;

    int slot = cap_slot_of(handle);
    unsigned gen = c->gen;

    int list[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int count = 0;
    collect_descendants(task, slot, gen, list, &count);

    for (int i = 0; i < count; i++) {
        int t = list[i] / CAP_MAX_CAPS;
        int s = list[i] % CAP_MAX_CAPS;
        cap_entry_t *d = &g_cap[t][s];
        d->used = 0;
        d->blob = -1;
        d->rights = 0;
        d->p_task = -1;
        d->p_slot = -1;
        d->p_gen = 0;
    }
    return 0;
}
