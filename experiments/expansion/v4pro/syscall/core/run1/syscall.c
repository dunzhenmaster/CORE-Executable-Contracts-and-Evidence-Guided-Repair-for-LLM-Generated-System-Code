#include "syscall.h"

#include <stdint.h>
#include <string.h>

/*
 * Simulated syscall layer.
 *
 * All kernel-side state lives in this module's own statics.  The staging
 * buffer is a fixed byte queue: SYS_PUSH appends at the tail, SYS_POP takes
 * bytes from the head and shifts the remainder forward, so the head is always
 * at offset 0.
 */

static unsigned char *s_user_base;
static size_t          s_user_size;

static unsigned char   s_staging[SYS_MAX_STAGING];
static size_t          s_staged;
static size_t          s_capacity = SYS_DEFAULT_STAGING;

static int             s_privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    s_user_base = user_base;
    s_user_size = user_size;
    s_staged    = 0;
    s_capacity  = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    s_privileged = (on != 0);
}

/* The length field is a 32-bit unsigned value in the low half of the register:
 * upper half must be zero and the value must be at least 1. */
static int length_bad(long a1)
{
    return ((unsigned long)a1 >> 32) != 0ul || (unsigned int)a1 == 0u;
}

/* True iff the whole [a0, a0+len) lies inside the registered user region.
 * Overflow-safe: offsets are compared against the registered size so that
 * a0 + len can never wrap past the region end. */
static int user_range_ok(long a0, size_t len)
{
    uintptr_t p, b, off;

    if (s_user_base == NULL || s_user_size == 0)
        return 0;
    p = (uintptr_t)a0;
    b = (uintptr_t)s_user_base;
    if (p < b)
        return 0;
    off = p - b;
    if (off > s_user_size)
        return 0;
    if (len > s_user_size - (size_t)off)
        return 0;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2)
{
    size_t len, n;

    (void)a2;

    switch (number) {
    case SYS_PUSH:
        if (length_bad(a1))
            return -SYS_EINVAL;
        len = (size_t)(unsigned int)a1;
        if (!user_range_ok(a0, len))
            return -SYS_EFAULT;
        if (len > s_capacity - s_staged)
            return -SYS_ENOSPC;
        memcpy(s_staging + s_staged, (const void *)(uintptr_t)a0, len);
        s_staged += len;
        return (long)s_staged;

    case SYS_POP:
        if (length_bad(a1))
            return -SYS_EINVAL;
        len = (size_t)(unsigned int)a1;
        if (s_staged == 0)
            return 0;                       /* no-op success, like read() on EOF */
        if (!user_range_ok(a0, len))
            return -SYS_EFAULT;
        n = (len < s_staged) ? len : s_staged;
        memcpy((void *)(uintptr_t)a0, s_staging, n);
        memmove(s_staging, s_staging + n, s_staged - n);
        s_staged -= n;
        return (long)n;

    case SYS_STAGE_SIZE:
        return (long)s_staged;

    case SYS_LIMIT:
        if (!s_privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING ||
            (unsigned long)a0 < (unsigned long)s_staged)
            return -SYS_EINVAL;
        s_capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
