#include "syscall.h"

#include <stdint.h>
#include <string.h>

/*
 * Simulated syscall layer.
 *
 * All state lives in these statics: the caller's user region, the kernel-side
 * staging byte queue (ring buffer inside a fixed array), the current capacity,
 * and the simulated privilege state. No dynamic allocation, no threads, no
 * signals, no barriers, no filesystem access.
 */

static unsigned char s_staging[SYS_MAX_STAGING];
static size_t s_capacity = SYS_DEFAULT_STAGING;
static size_t s_head = 0;   /* index of the oldest staged byte */
static size_t s_count = 0;  /* number of staged bytes */

static unsigned char *s_user_base = 0;
static size_t s_user_size = 0;

static int s_privileged = 0;

void sys_init(unsigned char *user_base, size_t user_size)
{
    s_user_base = user_base;
    s_user_size = user_size;
    s_capacity = SYS_DEFAULT_STAGING;
    s_head = 0;
    s_count = 0;
    s_privileged = 0;
}

void sys_env_set_privileged(int on)
{
    s_privileged = on ? 1 : 0;
}

/*
 * Extract and validate the 32-bit length field from a register:
 * low half must be >= 1, upper half must be zero.
 * Returns 0 and stores the length, or a negated error code.
 */
static long get_length(long reg, size_t *out)
{
    unsigned long lo = (unsigned long)reg & 0xFFFFFFFFUL;
    if (lo != (unsigned long)reg || lo == 0)
        return -SYS_EINVAL;
    *out = (size_t)lo;
    return 0;
}

/*
 * A raw address designates a user pointer only if the whole range
 * [addr, addr + len) lies inside the registered user region.
 */
static long check_user_range(long addr, size_t len)
{
    uintptr_t a = (uintptr_t)addr;
    uintptr_t base = (uintptr_t)s_user_base;
    uintptr_t off;

    if (s_user_base == 0 || s_user_size == 0)
        return -SYS_EFAULT;
    if (a < base)
        return -SYS_EFAULT;
    if (len > UINTPTR_MAX - a)
        return -SYS_EFAULT;

    /*
     * Reject addresses past the end of the region before subtracting: once
     * offset > size the subtraction below would wrap around and accept an
     * out-of-region range.
     */
    off = a - base;
    if (off > (uintptr_t)s_user_size)
        return -SYS_EFAULT;
    if (len > (uintptr_t)s_user_size - off)
        return -SYS_EFAULT;
    return 0;
}

static long sys_push(long a0, long a1)
{
    size_t len;
    long err = get_length(a1, &len);
    if (err != 0)
        return err;

    err = check_user_range(a0, len);
    if (err != 0)
        return err;

    if (len > s_capacity - s_count)
        return -SYS_ENOSPC;

    /* Append at the tail of the ring buffer (may wrap). */
    const unsigned char *src = (const unsigned char *)(uintptr_t)a0;
    size_t tail = (s_head + s_count) % s_capacity;
    size_t first = s_capacity - tail;
    if (first > len)
        first = len;
    memcpy(s_staging + tail, src, first);
    if (len > first)
        memcpy(s_staging, src + first, len - first);

    s_count += len;
    return (long)s_count;
}

static long sys_pop(long a0, long a1)
{
    size_t len;
    long err = get_length(a1, &len);
    if (err != 0)
        return err;

    err = check_user_range(a0, len);
    if (err != 0)
        return err;

    size_t n = len < s_count ? len : s_count;

    /* Take bytes from the head of the ring buffer (may wrap). */
    unsigned char *dst = (unsigned char *)(uintptr_t)a0;
    size_t first = s_capacity - s_head;
    if (first > n)
        first = n;
    memcpy(dst, s_staging + s_head, first);
    if (n > first)
        memcpy(dst + first, s_staging, n - first);

    s_head = (s_head + n) % s_capacity;
    s_count -= n;
    return (long)n;
}

static long sys_limit(long a0)
{
    if (!s_privileged)
        return -SYS_EPERM;

    unsigned long cap = (unsigned long)a0;
    if (cap < 1 || cap > SYS_MAX_STAGING)
        return -SYS_EINVAL;

    /*
     * Staged bytes leave the queue only through SYS_POP. A capacity that
     * cannot hold the bytes already staged would require discarding data, so
     * reject it and leave the queue untouched.
     */
    if ((size_t)cap < s_count)
        return -SYS_ENOSPC;

    /*
     * Rebuild the queue compacted at offset 0 under the new capacity. Every
     * staged byte is kept; the rebuild is required because the ring head may
     * lie beyond the new, smaller capacity.
     */
    static unsigned char tmp[SYS_MAX_STAGING];
    size_t keep = s_count;
    size_t start = s_head;
    for (size_t i = 0; i < keep; i++)
        tmp[i] = s_staging[(start + i) % s_capacity];
    memcpy(s_staging, tmp, keep);

    s_head = 0;
    s_count = keep;
    s_capacity = (size_t)cap;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH:
        return sys_push(a0, a1);
    case SYS_POP:
        return sys_pop(a0, a1);
    case SYS_STAGE_SIZE:
        return (long)s_count;
    case SYS_LIMIT:
        return sys_limit(a0);
    default:
        return -SYS_EINVAL;
    }
}
