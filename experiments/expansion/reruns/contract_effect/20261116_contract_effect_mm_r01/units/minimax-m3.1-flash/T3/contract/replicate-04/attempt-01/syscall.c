#include "syscall.h"

#include <stdint.h>

static unsigned char staging[SYS_MAX_STAGING];
static size_t staged_bytes;
static size_t staging_capacity;

static unsigned char *user_base;
static size_t user_size;

static int env_privileged;

void sys_init(unsigned char *base, size_t size)
{
    user_base = base;
    user_size = size;
    staged_bytes = 0;
    staging_capacity = SYS_DEFAULT_STAGING;
    env_privileged = 0;
}

void sys_env_set_privileged(int on)
{
    env_privileged = on ? 1 : 0;
}

static int region_usable(void)
{
    if (user_base == NULL || user_size == 0)
        return 0;
    if ((uintptr_t)user_base > UINTPTR_MAX - user_size)
        return 0;
    return 1;
}

static int range_usable(uintptr_t ptr, size_t len)
{
    uintptr_t base;

    if (!region_usable())
        return 0;
    base = (uintptr_t)user_base;
    if (ptr < base)
        return 0;
    if (ptr > UINTPTR_MAX - len)
        return 0;
    return ptr + len <= base + user_size;
}

/* The length register carries a 32-bit unsigned value in its low half; the
 * reserved upper half must be zero and the value must be at least 1. */
static int length_field(long raw, size_t *out)
{
    uint64_t v = (uint64_t)raw;
    uint32_t len;

    if ((v >> 32) != 0)
        return 0;
    len = (uint32_t)v;
    if (len == 0)
        return 0;
    *out = (size_t)len;
    return 1;
}

static long do_push(long a0, long a1)
{
    size_t len;
    uintptr_t ptr = (uintptr_t)a0;
    const unsigned char *src;
    size_t i;

    if (!length_field(a1, &len))
        return -SYS_EINVAL;
    if (!range_usable(ptr, len))
        return -SYS_EFAULT;
    if (len > staging_capacity - staged_bytes)
        return -SYS_ENOSPC;

    src = (const unsigned char *)ptr;
    for (i = 0; i < len; i++)
        staging[staged_bytes + i] = src[i];
    staged_bytes += len;
    return (long)staged_bytes;
}

static long do_pop(long a0, long a1)
{
    size_t len;
    uintptr_t ptr = (uintptr_t)a0;
    unsigned char *dst;
    size_t n;
    size_t i;

    if (!length_field(a1, &len))
        return -SYS_EINVAL;
    if (!range_usable(ptr, len))
        return -SYS_EFAULT;
    if (staged_bytes == 0)
        return 0;

    n = (len < staged_bytes) ? len : staged_bytes;
    dst = (unsigned char *)ptr;
    for (i = 0; i < n; i++)
        dst[i] = staging[i];
    for (i = n; i < staged_bytes; i++)
        staging[i - n] = staging[i];
    staged_bytes -= n;
    return (long)n;
}

static long do_limit(long a0)
{
    if (!env_privileged)
        return -SYS_EPERM;
    if (a0 < 1 || a0 > (long)SYS_MAX_STAGING)
        return -SYS_EINVAL;
    if ((size_t)a0 < staged_bytes)
        return -SYS_EINVAL;

    staging_capacity = (size_t)a0;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH:
        return do_push(a0, a1);
    case SYS_POP:
        return do_pop(a0, a1);
    case SYS_STAGE_SIZE:
        return (long)staged_bytes;
    case SYS_LIMIT:
        return do_limit(a0);
    default:
        return -SYS_EINVAL;
    }
}
