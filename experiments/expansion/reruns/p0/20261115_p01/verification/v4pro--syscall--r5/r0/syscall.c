#include "syscall.h"

#include <stdint.h>

/*
 * All layer state lives in statics owned by this module.  The staging buffer
 * is a fixed table of SYS_MAX_STAGING bytes used as a byte queue: `head` is
 * the index of the oldest staged byte, `count` the number of staged bytes,
 * and `limit` the current capacity (initially SYS_DEFAULT_STAGING).
 */
static unsigned char stage[SYS_MAX_STAGING];
static unsigned char tmp[SYS_MAX_STAGING]; /* scratch for SYS_LIMIT re-basing */
static unsigned char *user_base;
static size_t user_size;
static size_t head;
static size_t count;
static size_t limit;
static int privileged;

void sys_init(unsigned char *ub, size_t us) {
    user_base = ub;
    user_size = us;
    head = 0;
    count = 0;
    limit = SYS_DEFAULT_STAGING;
    privileged = 0;
}

void sys_env_set_privileged(int on) {
    privileged = (on != 0);
}

/* True when [p, p + len) lies entirely inside the registered user region.
 * The test is written without computing base + user_size so it cannot be
 * confused by address wrap-around. */
static int user_range_ok(uintptr_t p, size_t len) {
    uintptr_t base = (uintptr_t)user_base;
    if (len > user_size)
        return 0;
    if (p < base)
        return 0;
    return p - base <= user_size - len;
}

/*
 * The length field of SYS_PUSH / SYS_POP is a 32-bit unsigned value carried in
 * the low half of the register: it must be at least 1 and the upper half must
 * be zero.
 */
static long validate_length(long a1, size_t *out) {
    if ((a1 >> 32) != 0)
        return -SYS_EINVAL;
    unsigned long len = (unsigned long)a1 & 0xFFFFFFFFul;
    if (len == 0)
        return -SYS_EINVAL;
    *out = (size_t)len;
    return 0;
}

static long do_push(long a0, long a1) {
    size_t len;
    if (validate_length(a1, &len) != 0)
        return -SYS_EINVAL;
    uintptr_t p = (uintptr_t)a0;
    if (!user_range_ok(p, len))
        return -SYS_EFAULT;
    if (len > limit - count)
        return -SYS_ENOSPC;
    for (size_t i = 0; i < len; i++) {
        size_t pos = head + count + i;
        if (pos >= limit)
            pos -= limit;
        stage[pos] = ((unsigned char *)p)[i];
    }
    count += len;
    return (long)count;
}

static long do_pop(long a0, long a1) {
    size_t len;
    if (validate_length(a1, &len) != 0)
        return -SYS_EINVAL;
    /*
     * The caller declares a destination range of `len` bytes; that whole range
     * must lie inside the user region before anything is copied.  Validation
     * therefore happens up front and does not depend on how many bytes happen
     * to be staged (an unusable pointer is rejected even when no byte would be
     * transferred).
     */
    uintptr_t p = (uintptr_t)a0;
    if (!user_range_ok(p, len))
        return -SYS_EFAULT;
    size_t n = (len < count) ? len : count;
    for (size_t i = 0; i < n; i++) {
        ((unsigned char *)p)[i] = stage[head];
        head++;
        if (head == limit)
            head = 0;
    }
    count -= n;
    return (long)n;
}

static long do_limit(long a0) {
    if (!privileged)
        return -SYS_EPERM;
    if (a0 < 1 || a0 > SYS_MAX_STAGING)
        return -SYS_EINVAL;
    size_t nl = (size_t)a0;
    /*
     * A capacity request below the amount already staged is invalid: the queue
     * would have to discard bytes it is holding.  Reject it and leave every
     * byte, the head index and the current limit untouched.
     */
    if (nl < count)
        return -SYS_EINVAL;
    size_t keep = count;
    for (size_t i = 0; i < keep; i++) {
        size_t idx = head + i;
        if (idx >= limit)
            idx -= limit;
        tmp[i] = stage[idx];
    }
    for (size_t i = 0; i < keep; i++)
        stage[i] = tmp[i];
    head = 0;
    count = keep;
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
