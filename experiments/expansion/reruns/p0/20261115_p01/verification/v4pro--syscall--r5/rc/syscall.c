#include "syscall.h"

#include <stdint.h>
#include <string.h>

/*
 * All layer state lives in statics owned by this module.  The staging buffer
 * holds the staged bytes contiguously at its front: stage[0 .. count) is the
 * FIFO queue (oldest byte first) and `limit` is the current capacity
 * (initially SYS_DEFAULT_STAGING).  Keeping the queue at the front of the
 * buffer means a capacity change never has to relocate bytes, so the only
 * memory this module touches is the staging buffer and the user region.
 */
static unsigned char stage[SYS_MAX_STAGING];
static unsigned char *user_base;
static size_t user_size;
static size_t count;
static size_t limit;
static int privileged;

void sys_init(unsigned char *ub, size_t us) {
    user_base = ub;
    user_size = us;
    count = 0;
    limit = SYS_DEFAULT_STAGING;
    privileged = 0;
}

void sys_env_set_privileged(int on) {
    privileged = (on != 0);
}

/*
 * True when the whole range [p, p + len) lies inside the registered user
 * region.  An unregistered region (NULL base or zero size) admits no user
 * pointer at all.  The comparisons are done in offset space so that a
 * huge `p` (including p + len wrapping the address space) is rejected
 * instead of wrapping around.
 */
static int user_range_ok(uintptr_t p, size_t len) {
    if (user_base == NULL || user_size == 0)
        return 0;
    uintptr_t base = (uintptr_t)user_base;
    if (p < base)
        return 0;
    size_t off = (size_t)(p - base);
    if (off > user_size)
        return 0;
    if (len > user_size - off)
        return 0;
    return 1;
}

/*
 * The length field of SYS_PUSH / SYS_POP is a 32-bit unsigned value carried in
 * the low half of the register: it must be at least 1 and the upper half must
 * be zero.
 */
static long validate_length(long a1, size_t *out) {
    uint64_t v = (uint64_t)a1;
    if ((v >> 32) != 0)
        return -SYS_EINVAL;
    if (v == 0)
        return -SYS_EINVAL;
    *out = (size_t)v;
    return 0;
}

static long do_push(long a0, long a1) {
    size_t len;
    long err = validate_length(a1, &len);
    if (err != 0)
        return err;
    uintptr_t p = (uintptr_t)a0;
    /* The whole source range must be readable user memory. */
    if (!user_range_ok(p, len))
        return -SYS_EFAULT;
    /* Capacity check happens before any copying: no partial stores. */
    if (len > limit - count)
        return -SYS_ENOSPC;
    memcpy(stage + count, (const unsigned char *)p, len);
    count += len;
    return (long)count;
}

static long do_pop(long a0, long a1) {
    size_t len;
    long err = validate_length(a1, &len);
    if (err != 0)
        return err;
    uintptr_t p = (uintptr_t)a0;
    /*
     * The whole destination range [a0, a0 + length) must be writable user
     * memory, even when fewer bytes (or none) will actually be copied.
     */
    if (!user_range_ok(p, len))
        return -SYS_EFAULT;
    size_t n = (len < count) ? len : count;
    if (n == 0)
        return 0; /* empty queue: a successful no-op, like read() */
    memcpy((unsigned char *)p, stage, n);
    count -= n;
    if (count != 0)
        memmove(stage, stage + n, count);
    return (long)n;
}

static long do_limit(long a0) {
    if (!privileged)
        return -SYS_EPERM;
    if (a0 < 1 || a0 > SYS_MAX_STAGING)
        return -SYS_EINVAL;
    size_t nl = (size_t)a0;
    /* Shrinking below the staged bytes would lose data: reject, keep state. */
    if (nl < count)
        return -SYS_EINVAL;
    limit = nl;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;
    switch (number) {
    case SYS_PUSH:
        return do_push(a0, a1);
    case SYS_POP:
        return do_pop(a0, a1);
    case SYS_STAGE_SIZE:
        return (long)count;
    case SYS_LIMIT:
        return do_limit(a0);
    default:
        return -SYS_EINVAL;
    }
}
