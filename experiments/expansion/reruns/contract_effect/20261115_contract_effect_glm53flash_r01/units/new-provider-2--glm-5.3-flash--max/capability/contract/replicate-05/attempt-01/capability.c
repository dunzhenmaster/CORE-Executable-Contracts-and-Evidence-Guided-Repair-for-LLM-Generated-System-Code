#include <string.h>

#include "capability.h"

/*
 * Capability-based object manager (microkernel style).
 *
 * Handles are opaque tokens issued from a monotonic counter. Tokens are never
 * reissued -- not even across cap_init() -- so a revoked handle, a handle
 * invalidated by a blob destroy, or a handle whose slot was later reused can
 * never resolve again: they are simply bad handles (-CAP_EINVAL).
 *
 * Derivation is tracked per capability with a parent reference (parent task,
 * parent token). Because a granted capability always designates the same blob
 * as its parent, every live capability's parent is itself live (every kill
 * cascades transitively), so revoke can sweep descendants with a single pass.
 */

struct cap_slot {
    int used;          /* slot holds a live capability */
    int token;         /* handle value carried by this slot */
    int blob;          /* index into blob_table */
    int rights;        /* CAP_* bits held by this capability */
    int parent_task;   /* task holding the capability this derives from; -1 for roots */
    int parent_token;  /* token of that capability */
};

struct task_rec {
    int used;                          /* task exists (created via cap_task_create) */
    struct cap_slot caps[CAP_MAX_CAPS];
};

struct blob_rec {
    int used;
    int owner;                         /* owning task id */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct task_rec task_table[CAP_MAX_TASKS];
static struct blob_rec blob_table[CAP_MAX_BLOBS];

/* Monotonic token source; deliberately never reset (not even by cap_init). */
static int next_token = 1;

int cap_init(void)
{
    memset(task_table, 0, sizeof(task_table));
    memset(blob_table, 0, sizeof(blob_table));
    return 0;
}

int cap_task_create(void)
{
    for (int i = 0; i < CAP_MAX_TASKS; i++) {
        if (!task_table[i].used) {
            memset(&task_table[i], 0, sizeof(task_table[i]));
            task_table[i].used = 1;
            return i;
        }
    }
    return -1;
}

/* Resolve (task, handle) to the live capability slot carrying that token.
 * Tokens are unique, so a foreign handle (another task's value, even with a
 * coinciding slot number) or a stale one finds nothing here. */
static struct cap_slot *find_cap(int task, int handle)
{
    if (task < 0 || task >= CAP_MAX_TASKS || !task_table[task].used)
        return NULL;
    if (handle < 1)
        return NULL;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        struct cap_slot *c = &task_table[task].caps[i];
        if (c->used && c->token == handle)
            return c;
    }
    return NULL;
}

/* Kill the capability in slot s of task t and, transitively, every live
 * capability derived from it in any task. Each call kills exactly one slot,
 * so recursion terminates within the (finite) table. */
static void kill_cap_cascade(int t, int s)
{
    struct cap_slot *c = &task_table[t].caps[s];
    int tok = c->token;

    c->used = 0;
    for (int tt = 0; tt < CAP_MAX_TASKS; tt++) {
        if (!task_table[tt].used)
            continue;
        for (int ss = 0; ss < CAP_MAX_CAPS; ss++) {
            struct cap_slot *d = &task_table[tt].caps[ss];
            if (d->used && d->parent_task == t && d->parent_token == tok)
                kill_cap_cascade(tt, ss);
        }
    }
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b, s;
    struct cap_slot *c;

    if (task < 0 || task >= CAP_MAX_TASKS || !task_table[task].used)
        return -1;
    if (bytes == 0 || bytes > (unsigned long)CAP_BLOB_BYTES)
        return -1;

    b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blob_table[i].used) {
            b = i;
            break;
        }
    }
    if (b < 0)
        return -1;

    /* Verify the capability slot before committing any state. */
    s = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!task_table[task].caps[i].used) {
            s = i;
            break;
        }
    }
    if (s < 0)
        return -1;

    blob_table[b].used = 1;
    blob_table[b].owner = task;
    blob_table[b].size = bytes;
    memset(blob_table[b].data, 0, sizeof(blob_table[b].data));

    c = &task_table[task].caps[s];
    c->used = 1;
    c->token = next_token++;
    c->blob = b;
    c->rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    c->parent_task = -1;
    c->parent_token = 0;
    return c->token;
}

int cap_blob_destroy(int task, int handle)
{
    struct cap_slot *c = find_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;

    int b = c->blob;
    if (blob_table[b].owner != task)
        return -CAP_EPERM;

    /* Every capability on this blob in every task dies, including the
     * owner's own and everything derived from any of them. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_table[t].used)
            continue;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap_slot *d = &task_table[t].caps[s];
            if (d->used && d->blob == b)
                kill_cap_cascade(t, s);
        }
    }
    blob_table[b].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    struct cap_slot *c = find_cap(task, handle);
    if (!c)
        return (unsigned long)-1;
    return blob_table[c->blob].size;
}

int cap_rights(int task, int handle)
{
    struct cap_slot *c = find_cap(task, handle);
    if (!c)
        return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    struct cap_slot *c = find_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;

    struct blob_rec *bl = &blob_table[c->blob];
    /* Range check precedes the zero-length short circuit; overflow-safe. */
    if (off > bl->size || len > bl->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, bl->data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    struct cap_slot *c = find_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;

    struct blob_rec *bl = &blob_table[c->blob];
    if (off > bl->size || len > bl->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(bl->data + off, src, (size_t)len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    struct cap_slot *c = find_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !task_table[to_task].used)
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    int s = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!task_table[to_task].caps[i].used) {
            s = i;
            break;
        }
    }
    if (s < 0)
        return -CAP_ENOSPC;

    struct cap_slot *n = &task_table[to_task].caps[s];
    n->used = 1;
    n->token = next_token++;
    n->blob = c->blob;
    n->rights = rights;
    n->parent_task = task;
    n->parent_token = c->token;
    return n->token;
}

int cap_revoke(int task, int handle)
{
    struct cap_slot *c = find_cap(task, handle);
    if (!c)
        return -CAP_EINVAL;

    /* The called capability itself survives; every capability derived from
     * it, directly or transitively, in any task, is invalidated. */
    int tok = c->token;
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_table[t].used)
            continue;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap_slot *d = &task_table[t].caps[s];
            if (d->used && d->parent_task == task && d->parent_token == tok)
                kill_cap_cascade(t, s);
        }
    }
    return 0;
}
