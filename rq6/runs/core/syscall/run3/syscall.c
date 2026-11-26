#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* All kernel-side state lives in this module's static area. */

static unsigned char staging[SYS_MAX_STAGING];

static unsigned char *user_base;
static size_t user_size;
static int user_registered;

static size_t staged_bytes;
static size_t staging_capacity = SYS_DEFAULT_STAGING;

static int privileged;

/* True when [addr, addr+len) lies wholly inside the registered user region.
 * len is already known to fit in 32 bits (<= 0xFFFFFFFF). */
static int user_range_ok(long addr, unsigned long len)
{
    uintptr_t p;
    uintptr_t base;
    uintptr_t end;

    if (!user_registered)
        return 0;

    p = (uintptr_t)addr;
    base = (uintptr_t)user_base;
    end = base + user_size;

    /* Reject wrap-around of the designated range. */
    if (p > UINTPTR_MAX - (uintptr_t)len)
        return 0;

    if (p < base)
        return 0;
    if (p + (uintptr_t)len > end)
        return 0;

    return 1;
}

void sys_init(unsigned char *base, size_t size)
{
    user_base = base;
    user_size = size;
    user_registered = (base != NULL && size != 0);

    staged_bytes = 0;
    staging_capacity = SYS_DEFAULT_STAGING;
    privileged = 0;
}

void sys_env_set_privileged(int on)
{
    privileged = (on != 0);
}

long sys_call(long number, long a0, long a1, long a2)
{
    unsigned long raw_len;
    unsigned long len;

    (void)a2;

    switch (number) {
    case SYS_PUSH:
        /* Length field: 32-bit unsigned in the low half; upper bits reserved. */
        raw_len = (unsigned long)a1;
        if (raw_len > 0xFFFFFFFFUL)
            return -SYS_EINVAL;
        len = raw_len;
        if (len == 0)
            return -SYS_EINVAL;

        if (!user_range_ok(a0, len))
            return -SYS_EFAULT;

        if (len > (unsigned long)(staging_capacity - staged_bytes))
            return -SYS_ENOSPC;

        memcpy(staging + staged_bytes, (const void *)(uintptr_t)(unsigned long)a0, (size_t)len);
        staged_bytes += (size_t)len;
        return (long)staged_bytes;

    case SYS_POP:
        raw_len = (unsigned long)a1;
        if (raw_len > 0xFFFFFFFFUL)
            return -SYS_EINVAL;
        len = raw_len;
        if (len == 0)
            return -SYS_EINVAL;

        if (!user_range_ok(a0, len))
            return -SYS_EFAULT;

        if (staged_bytes == 0)
            return 0;

        {
            size_t n = (len < staged_bytes) ? (size_t)len : staged_bytes;

            memcpy((void *)(uintptr_t)(unsigned long)a0, staging, n);
            memmove(staging, staging + n, staged_bytes - n);
            staged_bytes -= n;
            return (long)n;
        }

    case SYS_STAGE_SIZE:
        return (long)staged_bytes;

    case SYS_LIMIT:
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        if ((size_t)a0 < staged_bytes)
            return -SYS_EINVAL;
        staging_capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
