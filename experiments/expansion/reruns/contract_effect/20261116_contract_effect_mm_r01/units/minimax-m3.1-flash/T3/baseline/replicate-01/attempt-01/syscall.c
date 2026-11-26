#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* Kernel-side staging queue: a circular byte buffer of the maximum size the
 * layout allows.  The current capacity (the limit) starts at
 * SYS_DEFAULT_STAGING and may be changed with SYS_LIMIT. */
static unsigned char g_stage[SYS_MAX_STAGING];
static size_t g_head;      /* index of the next byte to be popped */
static size_t g_count;     /* number of staged bytes */
static size_t g_capacity;  /* current staging capacity */

/* The single registered user region. */
static unsigned char *g_user_base;
static size_t g_user_size;

/* Simulated ambient CPU privilege state. */
static int g_privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = (user_base != NULL) ? user_size : 0;

    g_head = 0;
    g_count = 0;
    g_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    g_privileged = (on != 0);
}

/* The length register holds a 32-bit unsigned value in its low half; the
 * upper half is reserved and must be zero, and the value must be at least 1. */
static int parse_length(long a1, uint32_t *out)
{
    unsigned long raw = (unsigned long)a1;

    if ((raw >> 32) != 0UL)
        return 0;
    if ((uint32_t)raw == 0u)
        return 0;

    *out = (uint32_t)raw;
    return 1;
}

/* A user pointer designates a range only if the whole range lies inside the
 * registered region. */
static int range_is_user(uintptr_t addr, uintptr_t len)
{
    uintptr_t base, end;

    if (g_user_base == NULL || g_user_size == 0)
        return 0;

    base = (uintptr_t)g_user_base;
    end = base + (uintptr_t)g_user_size;
    if (end < base)          /* region wraps the address space */
        return 0;
    if (addr < base || addr > end)
        return 0;
    if (len > (uintptr_t)(end - addr))
        return 0;

    return 1;
}

static long sys_push(uintptr_t addr, uint32_t len)
{
    const unsigned char *src;
    size_t tail, first;

    if (!range_is_user(addr, (uintptr_t)len))
        return -SYS_EFAULT;
    if (g_count + (size_t)len > g_capacity)
        return -SYS_ENOSPC;

    src = (const unsigned char *)addr;
    tail = (g_head + g_count) % SYS_MAX_STAGING;

    first = SYS_MAX_STAGING - tail;
    if (first > (size_t)len)
        first = (size_t)len;
    memcpy(g_stage + tail, src, first);
    if ((size_t)len > first)
        memcpy(g_stage, src + first, (size_t)len - first);

    g_count += (size_t)len;
    return (long)g_count;
}

static long sys_pop(uintptr_t addr, uint32_t len)
{
    unsigned char *dst;
    size_t n, first;

    if (!range_is_user(addr, (uintptr_t)len))
        return -SYS_EFAULT;

    n = (g_count < (size_t)len) ? g_count : (size_t)len;
    if (n == 0)
        return 0;

    dst = (unsigned char *)addr;

    first = SYS_MAX_STAGING - g_head;
    if (first > n)
        first = n;
    memcpy(dst, g_stage + g_head, first);
    if (n > first)
        memcpy(dst + first, g_stage, n - first);

    g_head = (g_head + n) % SYS_MAX_STAGING;
    g_count -= n;

    return (long)n;
}

static long sys_limit(long a0)
{
    if (!g_privileged)
        return -SYS_EPERM;
    if (a0 < 1 || (unsigned long)a0 > (unsigned long)SYS_MAX_STAGING)
        return -SYS_EINVAL;
    if ((size_t)a0 < g_count)
        return -SYS_ENOSPC;

    g_capacity = (size_t)a0;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    uint32_t len;

    (void)a2;

    switch (number) {
    case SYS_PUSH:
        if (!parse_length(a1, &len))
            return -SYS_EINVAL;
        return sys_push((uintptr_t)a0, len);

    case SYS_POP:
        if (!parse_length(a1, &len))
            return -SYS_EINVAL;
        return sys_pop((uintptr_t)a0, len);

    case SYS_STAGE_SIZE:
        return (long)g_count;

    case SYS_LIMIT:
        return sys_limit(a0);

    default:
        return -SYS_EINVAL;
    }
}
