#ifndef CAPABILITY_H
#define CAPABILITY_H

#include <stddef.h>

/*
 * Capability-based object manager (microkernel style).
 *
 * Model
 * -----
 * Tasks are the principals; a blob is a byte buffer owned by the task that created
 * it. A task reaches a blob only through a capability: a slot in that task's own
 * capability table. Handles are tokens, not raw indices. Every call takes the task
 * id explicitly, and a handle obtained by one task is valid only for that task:
 * using it with another task id is a bad handle (-CAP_EINVAL), even if that other
 * task happens to hold a capability in the same slot.

 * Rights are a bitmask: CAP_READ, CAP_WRITE and CAP_GRANT. The creating task's
 * capability carries every right. A capability installed by cap_grant() is derived
 * from the caller's capability and carries at most the rights the caller held.

 * Rules
 * -----
 * - cap_read needs CAP_READ, cap_write needs CAP_WRITE, and cap_grant needs
 *   CAP_GRANT. A grant may not confer rights the caller does not hold, and the
 *   requested rights must be a non-empty subset of them: both the missing
 *   CAP_GRANT and an over-broad request are refusals of authority, answered with
 *   -CAP_EPERM. (Only a request that is empty or names undefined bits is a bad
 *   argument: -CAP_EINVAL.)
 * - cap_revoke(handle) revokes every capability derived (directly or transitively)
 *   from the given one, in every task. The given capability itself survives.
 * - Only the owning task may destroy a blob; any other task is refused with
 *   -CAP_EPERM. Destroying a blob invalidates every capability on that blob in
 *   every task, and those handle values must stay unusable afterwards even if the
 *   tables change (a blob slot may be reused by later creates). An invalidated or
 *   revoked handle is simply a bad handle, so calls on it fail with -CAP_EINVAL.
 * - A blob's usable range is [0, size): an offset must satisfy off <= size and a
 *   read or write must satisfy off + len <= size. Anything outside is -CAP_EFAULT
 *   and writes nothing.
 * - A zero-length read or write transfers nothing and does not examine the pointer:
 *   it returns 0. The range rule above still applies (off must be <= size). The
 *   initial bytes of a freshly created blob are not specified.
 * - Error codes (returned negated): -CAP_EPERM (no capability, or the capability
 *   lacks the right), -CAP_EINVAL (bad argument, bad handle, invalid rights),
 *   -CAP_ENOSPC (no free slot), -CAP_EFAULT (bad pointer or byte range).
 */

#define CAP_MAX_TASKS   6
#define CAP_MAX_BLOBS   8
#define CAP_MAX_CAPS    8      /* capability slots per task */
#define CAP_BLOB_BYTES  256    /* largest blob */

#define CAP_READ  1
#define CAP_WRITE 2
#define CAP_GRANT 4

#define CAP_EPERM  1
#define CAP_EINVAL 2
#define CAP_ENOSPC 3
#define CAP_EFAULT 4

/* Reset every task, blob and capability. Returns 0. */
int cap_init(void);

/* Create a task. Returns a task id (0 .. CAP_MAX_TASKS-1), or -1 if the table is
 * full. */
int cap_task_create(void);

/* Create a blob of `bytes` bytes owned by `task`, and install a capability for it
 * in that task's table with every right. `bytes` must be at least 1 and at most
 * CAP_BLOB_BYTES. Returns the handle (>= 0), or -1.
 *
 * Handles are opaque: only a value returned by a call may be passed back to one. */
int cap_blob_create(int task, unsigned long bytes);

/* Destroy a blob. Only the owning task may do this. */
int cap_blob_destroy(int task, int handle);

/* Size of the blob a capability designates, or (unsigned long)-1 if the capability
 * is invalid. */
unsigned long cap_blob_size(int task, int handle);

/* Rights held by this capability, or -1 if it is invalid. */
int cap_rights(int task, int handle);

/* Byte access inside a blob. Return the number of bytes transferred, or a negative
 * -CAP_* code. */
long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len);
long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len);

/* Install a capability for `to_task` on the same blob, derived from the caller's
 * capability, carrying exactly `rights`. Returns the handle installed in
 * `to_task`'s table (>= 0), or a negative -CAP_* code. */
int cap_grant(int task, int handle, int to_task, int rights);

/* Revoke every capability derived from this one. */
int cap_revoke(int task, int handle);

#endif /* CAPABILITY_H */
