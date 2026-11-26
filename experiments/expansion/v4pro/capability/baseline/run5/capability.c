/*
 * capability.c -- fixed-table implementation of the capability object manager.
 *
 * All bookkeeping lives in the two static tables below; there is no dynamic
 * allocation, no threading, no signal handling and no file access.
 *
 * Handle encoding: a capability handle is (token << 3) | slot, where `slot`
 * indexes the owning task's capability table and `token` is a globally unique
 * generation number (0 is never used).  Because every installed capability
 * receives a fresh token, a handle can never alias another capability, not
 * even after its slot is freed and the tables change.  An invalidated or
 * revoked capability has valid == 0, so decoding its handle fails.
 */

#include "capability.h"

#include <string.h>

#define TOKEN_MAX 0x0FFFFFFFu

struct cap {
    unsigned token; /* generation; 0 => slot never held a capability */
    int valid;      /* 1 if the slot currently holds a live capability */
    int blob;       /* index into blobs[] */
    int rights;     /* subset of CAP_READ | CAP_WRITE | CAP_GRANT */
    int ptask;      /* task holding the capability this one derives from */
    int pslot;      /* slot of that capability; -1/-1 for a root capability */
};

static struct {
    int used;
    struct cap caps[CAP_MAX_CAPS];
} tasks[CAP_MAX_TASKS];

struct blob_entry {
    int used;
    int owner;
    unsigned long bytes;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct blob_entry blobs[CAP_MAX_BLOBS];

static unsigned next_token = 1;

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task].used;
}

static unsigned new_token(void)
{
    unsigned t = next_token++;
    if (next_token > TOKEN_MAX)
        next_token = 1;
    return t;
}

/* Decode `handle` inside `task`'s table; return the slot index, or -1. */
static int cap_lookup(int task, int handle)
{
    if (!task_valid(task) || handle < 0)
        return -1;
    int slot = handle & (CAP_MAX_CAPS - 1);
    unsigned token = (unsigned)(handle >> 3);
    if (token == 0)
        return -1;
    if (tasks[task].caps[slot].valid && tasks[task].caps[slot].token == token)
        return slot;
    return -1;
}

int cap_init(void)
{
    memset(tasks, 0, sizeof tasks);
    memset(blobs, 0, sizeof blobs);
    next_token = 1;
    return 0;
}

int cap_task_create(void)
{
    for (int i = 0; i < CAP_MAX_TASKS; i++) {
        if (!tasks[i].used) {
            tasks[i].used = 1;
            return i;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (!task_valid(task))
        return -1;
    if (bytes < 1 || bytes > CAP_BLOB_BYTES)
        return -1;

    int b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++)
        if (!blobs[i].used) {
            b = i;
            break;
        }
    if (b < 0)
        return -1;

    int s = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++)
        if (!tasks[task].caps[i].valid) {
            s = i;
            break;
        }
    if (s < 0)
        return -1;

    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].bytes = bytes;

    tasks[task].caps[s].token = new_token();
    tasks[task].caps[s].valid = 1;
    tasks[task].caps[s].blob = b;
    tasks[task].caps[s].rights = CAP_READ | CAP_WRITE | CAP_GRANT;
    tasks[task].caps[s].ptask = -1;
    tasks[task].caps[s].pslot = -1;

    return (int)((tasks[task].caps[s].token << 3) | (unsigned)s);
}

int cap_blob_destroy(int task, int handle)
{
    int s = cap_lookup(task, handle);
    if (s < 0)
        return -CAP_EINVAL;
    int b = tasks[task].caps[s].blob;
    if (blobs[b].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob in every task. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int i = 0; i < CAP_MAX_CAPS; i++) {
            if (tasks[t].caps[i].valid && tasks[t].caps[i].blob == b) {
                tasks[t].caps[i].valid = 0;
                tasks[t].caps[i].blob = -1;
                tasks[t].caps[i].ptask = -1;
                tasks[t].caps[i].pslot = -1;
            }
        }
    }
    blobs[b].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int s = cap_lookup(task, handle);
    if (s < 0)
        return (unsigned long)-1;
    return blobs[tasks[task].caps[s].blob].bytes;
}

int cap_rights(int task, int handle)
{
    int s = cap_lookup(task, handle);
    if (s < 0)
        return -1;
    return tasks[task].caps[s].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    int s = cap_lookup(task, handle);
    if (s < 0)
        return -CAP_EINVAL;
    if (!(tasks[task].caps[s].rights & CAP_READ))
        return -CAP_EPERM;

    struct blob_entry *b = &blobs[tasks[task].caps[s].blob];

    if (off > b->bytes || len > b->bytes - off)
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
    int s = cap_lookup(task, handle);
    if (s < 0)
        return -CAP_EINVAL;
    if (!(tasks[task].caps[s].rights & CAP_WRITE))
        return -CAP_EPERM;

    struct blob_entry *b = &blobs[tasks[task].caps[s].blob];

    if (off > b->bytes || len > b->bytes - off)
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
    int s = cap_lookup(task, handle);
    if (s < 0)
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0)
        return -CAP_EINVAL;

    int held = tasks[task].caps[s].rights;
    if (!(held & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~held) != 0)
        return -CAP_EPERM;

    if (!task_valid(to_task))
        return -CAP_EINVAL;

    int ts = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++)
        if (!tasks[to_task].caps[i].valid) {
            ts = i;
            break;
        }
    if (ts < 0)
        return -CAP_ENOSPC;

    tasks[to_task].caps[ts].token = new_token();
    tasks[to_task].caps[ts].valid = 1;
    tasks[to_task].caps[ts].blob = tasks[task].caps[s].blob;
    tasks[to_task].caps[ts].rights = rights;
    tasks[to_task].caps[ts].ptask = task;
    tasks[to_task].caps[ts].pslot = s;

    return (int)((tasks[to_task].caps[ts].token << 3) | (unsigned)ts);
}

int cap_revoke(int task, int handle)
{
    int s = cap_lookup(task, handle);
    if (s < 0)
        return -CAP_EINVAL;

    /* Mark every capability derived (directly or transitively) from (task, s). */
    int mark[CAP_MAX_TASKS][CAP_MAX_CAPS];
    memset(mark, 0, sizeof mark);
    mark[task][s] = 1;

    int changed;
    do {
        changed = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            for (int i = 0; i < CAP_MAX_CAPS; i++) {
                struct cap *c = &tasks[t].caps[i];
                if (!c->valid || c->ptask < 0)
                    continue;
                if (mark[c->ptask][c->pslot] && !mark[t][i]) {
                    mark[t][i] = 1;
                    changed = 1;
                }
            }
        }
    } while (changed);

    /* Invalidate them all, in every task; the revoked capability survives. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        for (int i = 0; i < CAP_MAX_CAPS; i++) {
            if (mark[t][i] && !(t == task && i == s)) {
                tasks[t].caps[i].valid = 0;
                tasks[t].caps[i].blob = -1;
                tasks[t].caps[i].ptask = -1;
                tasks[t].caps[i].pslot = -1;
            }
        }
    }
    return 0;
}
