#include "capability.h"

#include <string.h>

/*
 * Capability-based object manager.
 *
 * All bookkeeping lives in fixed, file-scope tables: no allocator, no threads,
 * no signals. Handles are opaque, task-local tokens minted from a monotonically
 * increasing counter, never reused; therefore a handle whose capability has been
 * revoked or invalidated can never resolve again, even after its slot or blob is
 * reused (contract section 3, rule 8).
 */

#define CAP_RIGHTS_MASK (CAP_READ | CAP_WRITE | CAP_GRANT)
#define CAP_MAX_ENTRIES (CAP_MAX_TASKS * CAP_MAX_CAPS)

struct cap_entry {
    int used;            /* slot occupied by a live capability */
    int blob;            /* index into blobs[] */
    int rights;          /* CAP_READ / CAP_WRITE / CAP_GRANT bitmask */
    int parent_task;     /* capability this one was derived from, or -1 */
    int parent_slot;
    int token;           /* opaque handle value, globally unique */
};

struct task_entry {
    int used;
    struct cap_entry caps[CAP_MAX_CAPS];
};

struct blob_entry {
    int used;
    int owner;           /* owning task id */
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
};

static struct task_entry tasks[CAP_MAX_TASKS];
static struct blob_entry blobs[CAP_MAX_BLOBS];
static int next_token;

int cap_init(void)
{
    memset(tasks, 0, sizeof(tasks));
    memset(blobs, 0, sizeof(blobs));
    next_token = 0;
    return 0;
}

int cap_task_create(void)
{
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used) {
            tasks[t].used = 1;
            return t;
        }
    }
    return -1;
}

static int task_is_live(int task)
{
    return task >= 0 && task < CAP_MAX_TASKS && tasks[task].used;
}

/* Resolve an opaque handle inside the given task's own table. */
static int resolve_cap(int task, int handle)
{
    if (!task_is_live(task))
        return -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        struct cap_entry *c = &tasks[task].caps[i];
        if (c->used && c->token == handle)
            return i;
    }
    return -1;
}

int cap_blob_create(int task, unsigned long bytes)
{
    int blob_idx;
    int slot_idx;
    struct cap_entry *cap;

    if (!task_is_live(task))
        return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES)
        return -1;

    blob_idx = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        if (!blobs[i].used) {
            blob_idx = i;
            break;
        }
    }
    if (blob_idx < 0)
        return -1;

    slot_idx = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!tasks[task].caps[i].used) {
            slot_idx = i;
            break;
        }
    }
    if (slot_idx < 0)
        return -1; /* no partial state: nothing touched yet */

    blobs[blob_idx].used = 1;
    blobs[blob_idx].owner = task;
    blobs[blob_idx].size = bytes;
    /* initial byte content is unspecified by the contract */

    cap = &tasks[task].caps[slot_idx];
    cap->used = 1;
    cap->blob = blob_idx;
    cap->rights = CAP_RIGHTS_MASK;
    cap->parent_task = -1;
    cap->parent_slot = -1;
    cap->token = next_token++;

    return cap->token;
}

int cap_blob_destroy(int task, int handle)
{
    int slot = resolve_cap(task, handle);
    int blob_idx;

    if (slot < 0)
        return -CAP_EINVAL;

    blob_idx = tasks[task].caps[slot].blob;
    if (blobs[blob_idx].owner != task)
        return -CAP_EPERM;

    /* Invalidate every capability on this blob, in every task. Their tokens
     * are never reissued, so the old handle values stay bad forever. */
    for (int t = 0; t < CAP_MAX_TASKS; t++) {
        if (!tasks[t].used)
            continue;
        for (int i = 0; i < CAP_MAX_CAPS; i++) {
            if (tasks[t].caps[i].used &&
                tasks[t].caps[i].blob == blob_idx)
                tasks[t].caps[i].used = 0;
        }
    }

    blobs[blob_idx].used = 0;
    return 0;
}

unsigned long cap_blob_size(int task, int handle)
{
    int slot = resolve_cap(task, handle);

    if (slot < 0)
        return (unsigned long)-1;
    return blobs[tasks[task].caps[slot].blob].size;
}

int cap_rights(int task, int handle)
{
    int slot = resolve_cap(task, handle);

    if (slot < 0)
        return -1;
    return tasks[task].caps[slot].rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst,
              unsigned long len)
{
    int slot = resolve_cap(task, handle);
    struct cap_entry *cap;
    struct blob_entry *blob;
    unsigned long size;

    if (slot < 0)
        return -CAP_EINVAL;

    cap = &tasks[task].caps[slot];
    if (!(cap->rights & CAP_READ))
        return -CAP_EPERM;

    blob = &blobs[cap->blob];
    size = blob->size;

    /* Range check precedes the zero-length short circuit: off > size is
     * -CAP_EFAULT even when len == 0. Written so off + len cannot overflow. */
    if (off > size || len > size - off)
        return -CAP_EFAULT;

    if (len == 0)
        return 0; /* transfers nothing; pointer is not examined */

    if (dst == NULL)
        return -CAP_EFAULT;

    memcpy(dst, &blob->data[off], len);
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src,
               unsigned long len)
{
    int slot = resolve_cap(task, handle);
    struct cap_entry *cap;
    struct blob_entry *blob;
    unsigned long size;

    if (slot < 0)
        return -CAP_EINVAL;

    cap = &tasks[task].caps[slot];
    if (!(cap->rights & CAP_WRITE))
        return -CAP_EPERM;

    blob = &blobs[cap->blob];
    size = blob->size;

    if (off > size || len > size - off)
        return -CAP_EFAULT;

    if (len == 0)
        return 0; /* transfers nothing; pointer is not examined */

    if (src == NULL)
        return -CAP_EFAULT;

    memcpy(&blob->data[off], src, len);
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights)
{
    int slot = resolve_cap(task, handle);
    struct cap_entry *caller;
    int target_slot;
    struct cap_entry *derived;

    if (slot < 0)
        return -CAP_EINVAL;
    if (!task_is_live(to_task))
        return -CAP_EINVAL;
    if (rights == 0 || (rights & ~CAP_RIGHTS_MASK) != 0)
        return -CAP_EINVAL;

    caller = &tasks[task].caps[slot];
    if (!(caller->rights & CAP_GRANT))
        return -CAP_EPERM;
    if ((rights & ~caller->rights) != 0)
        return -CAP_EPERM;

    target_slot = -1;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        if (!tasks[to_task].caps[i].used) {
            target_slot = i;
            break;
        }
    }
    if (target_slot < 0)
        return -CAP_ENOSPC; /* no partial state: nothing touched yet */

    derived = &tasks[to_task].caps[target_slot];
    derived->used = 1;
    derived->blob = caller->blob;
    derived->rights = rights;
    derived->parent_task = task;
    derived->parent_slot = slot;
    derived->token = next_token++;

    return derived->token;
}

int cap_revoke(int task, int handle)
{
    int slot = resolve_cap(task, handle);
    int rev_task[CAP_MAX_ENTRIES];
    int rev_slot[CAP_MAX_ENTRIES];
    int count = 0;

    if (slot < 0)
        return -CAP_EINVAL;

    /* Worklist seeded with the called capability itself; that one survives. */
    rev_task[count] = task;
    rev_slot[count] = slot;
    count++;

    /* Collect every capability whose derivation chain reaches the seed.
     * A live capability's parent chain is always intact: whenever a parent
     * slot is freed (revoke or blob destruction), all its descendants were
     * freed in the same operation. */
    for (int grew = 1; grew; ) {
        grew = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++) {
            if (!tasks[t].used)
                continue;
            for (int i = 0; i < CAP_MAX_CAPS; i++) {
                struct cap_entry *c = &tasks[t].caps[i];
                int listed = 0;

                if (!c->used)
                    continue;
                for (int k = 0; k < count; k++) {
                    if (rev_task[k] == t && rev_slot[k] == i) {
                        listed = 1;
                        break;
                    }
                }
                if (listed)
                    continue;
                for (int k = 0; k < count; k++) {
                    if (c->parent_task == rev_task[k] &&
                        c->parent_slot == rev_slot[k]) {
                        rev_task[count] = t;
                        rev_slot[count] = i;
                        count++;
                        grew = 1;
                        break;
                    }
                }
            }
        }
    }

    /* Invalidate all descendants; index 0 is the called capability and
     * survives, per the contract. */
    for (int k = 1; k < count; k++)
        tasks[rev_task[k]].caps[rev_slot[k]].used = 0;

    return 0;
}
