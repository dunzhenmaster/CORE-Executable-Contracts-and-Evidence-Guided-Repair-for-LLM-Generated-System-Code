#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* The staged bytes are always kept packed at the front of the buffer:
 * staging[0..staged). PUSH appends at offset `staged`; POP copies the
 * oldest bytes out and shifts the remainder down. Because the queue is
 * never wrapped, a SYS_LIMIT capacity change needs no index fix-up. */
static unsigned char staging[SYS_MAX_STAGING];
static size_t staged;              /* number of valid bytes in staging */

static size_t capacity = SYS_DEFAULT_STAGING;

static unsigned char *user_base;
static size_t user_size;

static int privileged;

void sys_init(unsigned char *base, size_t size)
{
    staged = 0;
    capacity = SYS_DEFAULT_STAGING;
    user_base = base;
    user_size = size;
}

void sys_env_set_privileged(int on)
{
    privileged = on ? 1 : 0;
}

/* Check that the whole [ptr, ptr+len) range is a valid user range.
 * len must be non-zero (callers check length first). */
static int user_range_ok(unsigned long ptr, uint32_t len)
{
    unsigned long base;
    unsigned long end;

    if (user_base == NULL || user_size == 0)
        return 0;
    if (ptr == 0)
        return 0;
    base = (unsigned long)user_base;
    if (ptr < base)
        return 0;
    /* end = ptr + len, checked for overflow */
    if (len > UINT32_MAX || (unsigned long)len > ~(unsigned long)0 - ptr)
        return 0;
    end = ptr + (unsigned long)len;
    if (end < ptr)
        return 0;
    if (end - base > user_size)
        return 0;
    return 1;
}

static int parse_length(long a1, uint32_t *len_out)
{
    unsigned long v = (unsigned long)a1;

    if ((v >> 32) != 0)
        return 0;
    if ((uint32_t)v == 0)
        return 0;
    *len_out = (uint32_t)v;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2)
{
    uint32_t len;

    switch (number) {
    case SYS_PUSH:
        if (!parse_length(a1, &len))
            return -SYS_EINVAL;
        if (!user_range_ok((unsigned long)a0, len))
            return -SYS_EFAULT;
        if ((size_t)len > capacity - staged)
            return -SYS_ENOSPC;
        /* append len bytes at the tail of the packed queue */
        {
            unsigned char *src = (unsigned char *)a0;
            for (uint32_t i = 0; i < len; i++) {
                staging[staged] = src[i];
                staged++;
            }
        }
        return (long)staged;

    case SYS_POP:
        if (!parse_length(a1, &len))
            return -SYS_EINVAL;
        if (!user_range_ok((unsigned long)a0, len))
            return -SYS_EFAULT;
        if (staged == 0)
            return 0;
        {
            size_t n = staged < (size_t)len ? staged : (size_t)len;
            unsigned char *dst = (unsigned char *)a0;
            /* copy the oldest n bytes out ... */
            for (size_t i = 0; i < n; i++)
                dst[i] = staging[i];
            /* ... then shift the remaining bytes down so the queue
             * stays packed at staging[0..staged). */
            if (n < staged)
                memmove(staging, staging + n, staged - n);
            staged -= n;
            return (long)n;
        }

    case SYS_STAGE_SIZE:
        return (long)staged;

    case SYS_LIMIT:
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING || (size_t)a0 < staged)
            return -SYS_EINVAL;
        capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }

    (void)a2;
}
