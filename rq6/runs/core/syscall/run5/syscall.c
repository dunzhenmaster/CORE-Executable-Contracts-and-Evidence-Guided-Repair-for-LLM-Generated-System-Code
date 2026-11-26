#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* All kernel-side state lives in statics owned by this layer. */
static unsigned char staging[SYS_MAX_STAGING];
static size_t staged_len;
static size_t capacity;
static unsigned char *user_base;
static size_t user_size;
static int privileged;

/* The whole [ptr, ptr + len) range must lie inside the registered region.
 * Works on raw addresses and avoids any address arithmetic overflow. */
static int user_range_ok(unsigned long ptr, size_t len)
{
    uintptr_t base;
    uintptr_t p;
    size_t off;

    if (user_base == NULL || user_size == 0)
        return 0;

    base = (uintptr_t)user_base;
    p = (uintptr_t)ptr;

    if (p < base)
        return 0;

    off = (size_t)(p - base);
    if (off > user_size)
        return 0;
    if (len > user_size - off)
        return 0;

    return 1;
}

void sys_init(unsigned char *base, size_t size)
{
    user_base = base;
    user_size = size;
    staged_len = 0;
    capacity = SYS_DEFAULT_STAGING;
    privileged = 0;
}

void sys_env_set_privileged(int on)
{
    privileged = on ? 1 : 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    size_t len;

    (void)a2;

    switch (number) {
    case SYS_PUSH:
        /* Length field: low 32 bits, at least 1, reserved upper bits zero. */
        if (a1 <= 0 || (unsigned long)a1 > 0xFFFFFFFFUL)
            return -SYS_EINVAL;
        len = (size_t)(unsigned long)a1;

        if (!user_range_ok((unsigned long)a0, len))
            return -SYS_EFAULT;

        if (len > capacity - staged_len)
            return -SYS_ENOSPC;

        /* Copy only after every check passed: no partial copy. */
        memcpy(staging + staged_len, (const void *)(uintptr_t)(unsigned long)a0, len);
        staged_len += len;
        return (long)staged_len;

    case SYS_POP:
        if (a1 <= 0 || (unsigned long)a1 > 0xFFFFFFFFUL)
            return -SYS_EINVAL;
        len = (size_t)(unsigned long)a1;

        if (!user_range_ok((unsigned long)a0, len))
            return -SYS_EFAULT;

        if (staged_len == 0)
            return 0;

        {
            size_t n = len < staged_len ? len : staged_len;

            memcpy((void *)(uintptr_t)(unsigned long)a0, staging, n);
            if (n < staged_len)
                memmove(staging, staging + n, staged_len - n);
            staged_len -= n;
            return (long)n;
        }

    case SYS_STAGE_SIZE:
        return (long)staged_len;

    case SYS_LIMIT:
        if (!privileged)
            return -SYS_EPERM;
        if (a0 <= 0 || (unsigned long)a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        if ((size_t)(unsigned long)a0 < staged_len)
            return -SYS_EINVAL;
        capacity = (size_t)(unsigned long)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
