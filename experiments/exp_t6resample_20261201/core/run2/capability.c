/*
 * Capability-based object manager.
 *
 * Design notes
 * ------------
 * Handles are opaque tokens: every capability slot carries a globally unique,
 * monotonically increasing token value, and a handle is that token. A handle is
 * therefore only meaningful for the task whose table holds the matching token,
 * and once a slot is invalidated its token is never handed out again, so an
 * invalidated handle keeps failing forever even if the table slot (or the blob
 * slot) is reused by a later call.
 *
 * Derivation is tracked per capability as (parent_task, parent_token). Revoking
 * a capability walks every capability in every task whose parent reference
 * points at the revoked one, recursively.
 */

#include "capability.h"

#include <string.h>

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

struct cap_slot {
    int used;
    int token;        /* the opaque handle value for this capability */
    int blob;         /* index into blobs[] */
    int rights;       /* CAP_READ | CAP_WRITE | CAP_GRANT */
    int parent_task;  /* task owning the capability this was derived from */
    int parent_token; /* token of that parent capability */
};

struct blob_slot {
    int used;
    int owner;        /* owning task */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct cap_slot caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static struct blob_slot blobs[CAP_MAX_BLOBS];
static int task_alive[CAP_MAX_TASKS];
static unsigned long token_counter = 0;

/* ---------------------------------------------------------------- helpers */

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && task_alive[task];
}

static int token_in_use(int token)
{
    int t, s;

    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (s = 0; s < CAP_MAX_CAPS; s++)
            if (caps[t][s].used && caps[t][s].token == token)
                return 1;
    return 0;
}

/* Allocate a fresh, never-before-issued handle value. */
static int alloc_token(void)
{
    int token;

    for (;;) {
        token_counter++;
        if (token_counter > 0x7fffffffUL)
            token_counter = 1;
        token = (int)token_counter;
        if (!token_in_use(token))
            return token;
    }
}

/* Slot of the capability `handle` inside `task`'s table, or -1. */
static int find_cap(int task, int handle)
{
    int s;

    if (!task_valid(task))
        return -1;
    for (s = 0; s < CAP_MAX_CAPS; s++) {
        if (caps[task][s].used && caps[task][s].token == handle)
            return s;
    }
    return -1;
}

static int find_free_cap(int task)
{
    int s;

    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (!caps[task][s].used)
            return s;
    return -1;
}

/* Free every capability derived, directly or transitively, from (ptask, pslot).
 * The capability at (ptask, pslot) itself is left alone. */
static void cascade_free(int ptask, int pslot)
{
    int ptoken;
    int t, s;

    if (pslot < 0)
        return;
    ptoken = caps[ptask][pslot].token;
    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            struct cap_slot *c = &caps[t][s];

            if (c->used && c->parent_task == ptask && c->parent_token == ptoken) {
                c->used = 0;
                c->parent_task = -1;
                c->parent_token = 0;
                cascade_free(t, s);
            }
        }
    }
}

/* ------------------------------------------------------------------- API */

int cap_init(void)
{
    int t, s, b;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        task_alive[t] = 0;
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            caps[t][s].used = 0;
            caps[t][s].token = 0;
            caps[t][s].blob = -1;
            caps[t][s].rights = 0;
            caps[t][s].parent_task = -1;
            caps[t][s].parent_token = 0;
        }
    }
    for (b = 0; b < CAP_MAX_BLOBS; b++) {
        blobs[b].used = 0;
        blobs[b].owner = -1;
        blobs[b].size = 0;
        memset(blobs[b].data, 0, sizeof(blobs[b].data));
    }
    /* The token counter is deliberately not reset: handle values must never be
     * reused, otherwise a handle invalidated before cap_init() could alias a
     * capability created afterwards. */
    return 0;
}

int cap_task_create(void)
{
    int t;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_alive[t]) {
            task_alive[t] = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int b, s;

    if (!task_valid(task))
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;
    b = -1;
    for (s = 0; s < CAP_MAX_BLOBS; s++) {
        if (!blobs[s].used) {
            b = s;
            break;
        }
    }
    if (b < 0)
        return -1;
    s = find_free_cap(task);
    if (s < 0)
        return -1; /* no partial state: nothing has been committed yet */

    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    memset(blobs[b].data, 0, CAP_BLOB_BYTES);

    caps[task][s].used = 1;
    caps[task][s].token = alloc_token();
    caps[task][s].blob = b;
    caps[task][s].rights = CAP_ALL_RIGHTS;
    caps[task][s].parent_task = -1;
    caps[task][s].parent_token = 0;

    return caps[task][s].token;
}

int cap_blob_destroy(int task, int handle)
{
    int slot, b, t, s;

    slot = find_cap(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    b = caps[task][slot].blob;
    if (b < 0 || b >= CAP_MAX_BLOBS || !blobs[b].used)
        return -CAP_EINVAL;
    if (blobs[b].owner != task)
        return -CAP_EPERM;

    for (t = 0; t < CAP_MAX_TASKS; t++) {
        for (s = 0; s < CAP_MAX_CAPS; s++) {
            if (caps[t][s].used && caps[t][s].blob == b) {
                caps[t][s].used = 0;
                caps[t][s].parent_task = -1;
                caps[t][s].parent_token = 0;
            }
        }
    }
    blobs[b].used = 0;
    blobs[b].owner = -1;
    blobs[b].size = 0;

    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int slot;

    slot = find_cap(task, handle);
    if (slot < 0)
        return (unsigned long)-1;
    return blobs[caps[task][slot].blob].size;
}

int cap_rights(int task, int handle)
{
    int slot;

    slot = find_cap(task, handle);
    if (slot < 0)
        return -1;
    return caps[task][slot].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    int slot;
    struct cap_slot *c;
    struct blob_slot *b;

    slot = find_cap(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    c = &caps[task][slot];
    if (!(c->rights & CAP_READ))
        return -CAP_EPERM;
    b = &blobs[c->blob];
    if (!b->used)
        return -CAP_EINVAL;
    if (off > b->size || len > b->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CAP_EFAULT;
    memcpy(dst, b->data + off, (size_t)len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    int slot;
    struct cap_slot *c;
    struct blob_slot *b;

    slot = find_cap(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    c = &caps[task][slot];
    if (!(c->rights & CAP_WRITE))
        return -CAP_EPERM;
    b = &blobs[c->blob];
    if (!b->used)
        return -CAP_EINVAL;
    if (off > b->size || len > b->size - off)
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
    int slot, target_slot;
    struct cap_slot *c;

    slot = find_cap(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    if (!task_valid(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;

    c = &caps[task][slot];
    if (!(c->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~c->rights) != 0)
        return -CAP_EPERM;

    target_slot = find_free_cap(to_task);
    if (target_slot < 0)
        return -CAP_ENOSPC;

    caps[to_task][target_slot].used = 1;
    caps[to_task][target_slot].token = alloc_token();
    caps[to_task][target_slot].blob = c->blob;
    caps[to_task][target_slot].rights = rights;
    caps[to_task][target_slot].parent_task = task;
    caps[to_task][target_slot].parent_token = c->token;

    return caps[to_task][target_slot].token;
}

int cap_revoke(int task, int handle)
{
    int slot;

    slot = find_cap(task, handle);
    if (slot < 0)
        return -CAP_EINVAL;
    cascade_free(task, slot);
    return 0;
}
