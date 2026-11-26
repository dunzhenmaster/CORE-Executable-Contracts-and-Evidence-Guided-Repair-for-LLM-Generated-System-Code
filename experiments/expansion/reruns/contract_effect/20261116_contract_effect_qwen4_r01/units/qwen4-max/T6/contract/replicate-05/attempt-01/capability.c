#include "capability.h"

#include <string.h>

#define CAP_ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)
#define TOTAL_SLOTS (CAP_MAX_TASKS * CAP_MAX_CAPS)

struct blob {
    int used;
    int owner;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

struct caprec {
    int used;
    int token;
    int owner;
    int slot;
    int blob;
    int rights;
    int parent; /* record index of the capability this one derives from, -1 for owner caps */
};

static int task_used[CAP_MAX_TASKS];
static int task_slot[CAP_MAX_TASKS][CAP_MAX_CAPS]; /* record index or -1 */
static struct blob blobs[CAP_MAX_BLOBS];
static struct caprec recs[TOTAL_SLOTS];
static int next_token;

int cap_init(void)
{
    memset(task_used, 0, sizeof(task_used));
    memset(blobs, 0, sizeof(blobs));
    memset(recs, 0, sizeof(recs));
    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int s = 0; s < CAP_MAX_CAPS; s++)
            task_slot[t][s] = -1;
    next_token = 1;
    return 0;
}

static int task_valid(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && task_used[task];
}

/* A handle is a token: it resolves only inside the owning task's table, and
 * only while the record it names is still the one installed in that slot. */
static int lookup(int task, int handle)
{
    if (!task_valid(task) || handle < 0)
        return -1;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        int r = task_slot[task][s];
        if (r >= 0 && recs[r].used && recs[r].token == handle)
            return r;
    }
    return -1;
}

static void kill_rec(int r)
{
    task_slot[recs[r].owner][recs[r].slot] = -1;
    recs[r].used = 0;
}

static int free_rec(void)
{
    for (int i = 0; i < TOTAL_SLOTS; i++)
        if (!recs[i].used)
            return i;
    return -1;
}

static int install(int task, int slot, int blob, int rights, int parent)
{
    int r = free_rec();
    if (r < 0)
        return -1;
    recs[r].used = 1;
    recs[r].token = next_token++;
    recs[r].owner = task;
    recs[r].slot = slot;
    recs[r].blob = blob;
    recs[r].rights = rights;
    recs[r].parent = parent;
    task_slot[task][slot] = r;
    return recs[r].token;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!task_used[t]) {
            task_used[t] = 1;
            return t;
        }
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    if (!task_valid(task) || bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    int b = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++)
        if (!blobs[i].used) { b = i; break; }
    if (b < 0)
        return -1;

    int s = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++)
        if (task_slot[task][i] < 0) { s = i; break; }
    if (s < 0)
        return -1;

    if (free_rec() < 0)
        return -1;

    blobs[b].used = 1;
    blobs[b].owner = task;
    blobs[b].size = bytes;
    return install(task, s, b, CAP_ALL_RIGHTS, -1);
}

int cap_blob_destroy(int task, int handle)
{
    int r = lookup(task, handle);
    if (r < 0)
        return -CAP_EINVAL;
    int b = recs[r].blob;
    if (blobs[b].owner != task)
        return -CAP_EPERM;

    /* Every capability on this blob dies with it; derivation never crosses
     * blobs, so no surviving record can reference a killed one. */
    for (int i = 0; i < TOTAL_SLOTS; i++)
        if (recs[i].used && recs[i].blob == b)
            kill_rec(i);
    blobs[b].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int r = lookup(task, handle);
    if (r < 0)
        return (unsigned long)-1;
    return blobs[recs[r].blob].size;
}

int cap_rights(int task, int handle)
{
    int r = lookup(task, handle);
    if (r < 0)
        return -1;
    return recs[r].rights;
}

static long transfer(int task, int handle, unsigned long off, void *buf,
                     unsigned long len, int need_right, int is_write)
{
    int r = lookup(task, handle);
    if (r < 0)
        return -CAP_EINVAL;
    if (!(recs[r].rights & need_right))
        return -CAP_EPERM;

    struct blob *bl = &blobs[recs[r].blob];
    if (off > bl->size || len > bl->size - off)
        return -CAP_EFAULT;
    if (len == 0)
        return 0;
    if (buf == NULL)
        return -CAP_EFAULT;

    if (is_write)
        memcpy(bl->data + off, buf, len);
    else
        memcpy(buf, bl->data + off, len);
    return (long)len;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len)
{
    return transfer(task, handle, off, dst, len, CAP_READ, 0);
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len)
{
    return transfer(task, handle, off, (void *)src, len, CAP_WRITE, 1);
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int r = lookup(task, handle);
    if (r < 0 || !task_valid(to_task) || rights == 0 ||
        (rights & ~CAP_ALL_RIGHTS) != 0)
        return -CAP_EINVAL;
    if (!(recs[r].rights & CAP_GRANT) || (rights & ~recs[r].rights) != 0)
        return -CAP_EPERM;

    int s = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++)
        if (task_slot[to_task][i] < 0) { s = i; break; }
    if (s < 0)
        return -CAP_ENOSPC;

    return install(to_task, s, recs[r].blob, rights, r);
}

int cap_revoke(int task, int handle)
{
    int root = lookup(task, handle);
    if (root < 0)
        return -CAP_EINVAL;

    static int doomed[TOTAL_SLOTS];
    memset(doomed, 0, sizeof(doomed));
    doomed[root] = 1; /* marker only; the root itself survives */

    int changed;
    do {
        changed = 0;
        for (int i = 0; i < TOTAL_SLOTS; i++) {
            if (recs[i].used && !doomed[i] && recs[i].parent >= 0 &&
                doomed[recs[i].parent]) {
                doomed[i] = 1;
                changed = 1;
            }
        }
    } while (changed);

    for (int i = 0; i < TOTAL_SLOTS; i++)
        if (doomed[i] && i != root)
            kill_rec(i);
    return 0;
}