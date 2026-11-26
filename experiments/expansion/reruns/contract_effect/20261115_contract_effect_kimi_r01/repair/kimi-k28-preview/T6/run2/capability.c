#include "capability.h"

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

typedef struct {
    int      in_use;          /* slot currently holds a live capability */
    int      owner;           /* task id this handle is bound to (-1 = none) */
    unsigned gen;             /* bumped on every (re)allocation: stale handles die */
    int      blob;            /* index into g_blobs, or -1 */
    int      rights;
    unsigned long instance;   /* unique id of this capability instance */
    unsigned long parent;     /* instance id of the granting capability, 0 = root */
} cap_slot_t;

typedef struct {
    int      in_use;
    int      owner;           /* task id that owns this blob */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
} blob_slot_t;

typedef struct {
    int        in_use;
    cap_slot_t caps[CAP_MAX_CAPS];
} task_slot_t;

static task_slot_t g_tasks[CAP_MAX_TASKS];
static blob_slot_t g_blobs[CAP_MAX_BLOBS];
static unsigned long g_next_instance; /* monotonically increasing, never 0 */
static unsigned g_next_gen;           /* global: every (re)allocation draws a
                                       * fresh gen, so a handle issued to one
                                       * task can never resolve in another
                                       * task's table, even slot- and
                                       * generation-number collisions included */

static int valid_task(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && g_tasks[task].in_use;
}

/* Locate the slot a handle designates. Handles are task-local tokens:
 * handle = (gen << 3) | slot. A stale handle (wrong gen) never resolves. */
static cap_slot_t *find_slot(int task, int handle)
{
    cap_slot_t *s;

    if (handle < 0)
        return 0;
    s = &g_tasks[task].caps[handle & (CAP_MAX_CAPS - 1)];
    if (!s->in_use || s->owner != task || s->gen != (unsigned)(handle >> 3))
        return 0;
    return s;
}

int cap_init(void)
{
    int t, c, b;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        g_tasks[t].in_use = 0;
        for (c = 0; c < CAP_MAX_CAPS; c++) {
            g_tasks[t].caps[c].in_use = 0;
            g_tasks[t].caps[c].owner = -1;
            g_tasks[t].caps[c].gen = 0;
            g_tasks[t].caps[c].blob = -1;
            g_tasks[t].caps[c].rights = 0;
            g_tasks[t].caps[c].instance = 0;
            g_tasks[t].caps[c].parent = 0;
        }
    }
    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        g_blobs[b].in_use = 0;
        g_blobs[b].owner = -1;
        g_blobs[b].size = 0;
    }
    g_next_instance = 1;
    g_next_gen = 1;
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].in_use) {
            g_tasks[t].in_use = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b, c, slot = -1;

    if (!valid_task(task) || bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;
    for (b = 0; b < CAP_MAX_BLOBS; b++)
        if (!g_blobs[b].in_use)
            break;
    if (b == CAP_MAX_BLOBS)
        return -1;
    for (c = 0; c < CAP_MAX_CAPS; c++)
        if (!g_tasks[task].caps[c].in_use) {
            slot = c;
            break;
        }
    if (slot < 0)
        return -1;

    g_blobs[b].in_use = 1;
    g_blobs[b].owner = task;
    g_blobs[b].size = bytes;

    {
        cap_slot_t *s = &g_tasks[task].caps[slot];
        s->in_use = 1;
        s->owner = task; /* the handle is valid only for this task */
        s->gen = g_next_gen++; /* unique across every task and allocation */
        s->blob = b;
        s->rights = CAP_ALL_RIGHTS;
        s->instance = g_next_instance++;
        s->parent = 0;
        return (int)((s->gen << 3) | (unsigned)slot);
    }
}

static void kill_slot(cap_slot_t *s)
{
    s->in_use = 0;
    s->owner = -1;
    s->gen = g_next_gen++; /* the old handle value is dead forever */
    s->blob = -1;
    s->rights = 0;
    s->instance = 0;
    s->parent = 0;
}

int cap_blob_destroy(int task, int handle)
{
    cap_slot_t *s;
    int b, t, c;

    if (!valid_task(task))
        return -CAP_EINVAL;
    s = find_slot(task, handle);
    if (!s)
        return -CAP_EINVAL;
    if (g_blobs[s->blob].owner != task)
        return -CAP_EPERM;

    b = s->blob;
    g_blobs[b].in_use = 0;
    g_blobs[b].owner = -1;
    g_blobs[b].size = 0;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!g_tasks[t].in_use)
            continue;
        for (c = 0; c < CAP_MAX_CAPS; c++) {
            cap_slot_t *x = &g_tasks[t].caps[c];
            if (x->in_use && x->blob == b)
                kill_slot(x);
        }
    }
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    cap_slot_t *s;

    if (!valid_task(task))
        return (unsigned long)-1;
    s = find_slot(task, handle);
    if (!s)
        return (unsigned long)-1;
    return g_blobs[s->blob].size;
}

int cap_rights(int task, int handle)
{
    cap_slot_t *s;

    if (!valid_task(task))
        return -1;
    s = find_slot(task, handle);
    if (!s)
        return -1;
    return s->rights;
}

static long do_io(int task, int handle, unsigned long off, void *buf,
                  unsigned long len, int is_write)
{
    cap_slot_t *s;
    blob_slot_t *b;
    unsigned long avail;

    if (!valid_task(task))
        return -CAP_EINVAL;
    s = find_slot(task, handle);
    if (!s)
        return -CAP_EINVAL;
    if (!(s->rights & (is_write ? CAP_WRITE : CAP_READ)))
        return -CAP_EPERM;

    b = &g_blobs[s->blob];
    avail = b->size;
    if (off > avail || len > avail - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (!buf)
        return -CAP_EFAULT;
    if (is_write) {
        unsigned char *d = b->data + off;
        const unsigned char *src = (const unsigned char *)buf;
        unsigned long i;
        for (i = 0; i < len; i++)
            d[i] = src[i];
    } else {
        unsigned char *dst = (unsigned char *)buf;
        const unsigned char *src = b->data + off;
        unsigned long i;
        for (i = 0; i < len; i++)
            dst[i] = src[i];
    }
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    return do_io(task, handle, off, dst, len, 0);
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    return do_io(task, handle, off, (void *)src, len, 1);
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    cap_slot_t *s, *d;
    int c, slot = -1;

    if (!valid_task(task) || !valid_task(to_task))
        return -CAP_EINVAL;
    s = find_slot(task, handle);
    if (!s)
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(s->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~s->rights) != 0)
        return -CAP_EPERM;
    for (c = 0; c < CAP_MAX_CAPS; c++)
        if (!g_tasks[to_task].caps[c].in_use) {
            slot = c;
            break;
        }
    if (slot < 0)
        return -CAP_ENOSPC;

    d = &g_tasks[to_task].caps[slot];
    d->in_use = 1;
    d->owner = to_task; /* the new handle belongs to the receiving task */
    d->gen = g_next_gen++;
    d->blob = s->blob;
    d->rights = rights;
    d->instance = g_next_instance++;
    d->parent = s->instance;
    return (int)((d->gen << 3) | (unsigned)slot);
}

/* Invalidevery live capability derived (directly or transitively) from
 * the capability instance `root`. BFS from root down the live derivation
 * graph: only links from still-live capabilities are traversed, and every
 * capability whose parent is in the kill set is itself killed, so the
 * transitive closure is complete regardless of table order. */
static void revoke_descendants(unsigned long root)
{
    unsigned long wave[CAP_MAX_TASKS * CAP_MAX_CAPS];
    unsigned long next[CAP_MAX_TASKS * CAP_MAX_CAPS];
    unsigned wn, nn;
    int t, c, i;

    wave[0] = root;
    wn = 1;
    while (wn > 0) {
        nn = 0;
        for (t = 0; t < CAP_MAX_TASKS; t++) {
            if (!g_tasks[t].in_use)
                continue;
            for (c = 0; c < CAP_MAX_CAPS; c++) {
                cap_slot_t *x = &g_tasks[t].caps[c];
                unsigned long inst;
                int is_child;

                if (!x->in_use)
                    continue;
                /* is x's live parent among the instances killed this wave? */
                is_child = 0;
                for (i = 0; i < (int)wn; i++)
                    if (x->parent == wave[i]) {
                        is_child = 1;
                        break;
                    }
                if (!is_child)
                    continue;
                inst = x->instance;
                kill_slot(x);
                next[nn++] = inst;
            }
        }
        for (i = 0; i < (int)nn; i++)
            wave[i] = next[i];
        wn = nn;
    }
}

int cap_revoke(int task, int handle)
{
    cap_slot_t *s;

    if (!valid_task(task))
        return -CAP_EINVAL;
    s = find_slot(task, handle);
    if (!s)
        return -CAP_EINVAL;
    revoke_descendants(s->instance);
    return 0;
}
