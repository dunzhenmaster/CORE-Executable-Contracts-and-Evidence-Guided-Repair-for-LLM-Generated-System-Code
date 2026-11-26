#include "syscall.h"

#include <stdint.h>
#include <string.h>

static unsigned char *g_user_base;
static size_t         g_user_size;

static unsigned char  g_stage[SYS_MAX_STAGING];
static size_t         g_head;      /* index of the oldest staged byte */
static size_t         g_count;     /* number of staged bytes */
static size_t         g_capacity = SYS_DEFAULT_STAGING;

static int            g_privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;
    g_head = 0;
    g_count = 0;
    g_capacity = SYS_DEFAULT_STAGING;
    memset(g_stage, 0, sizeof g_stage);
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

/* A user pointer designates `len` bytes starting at `up`; it is usable only
 * if that whole range lies inside the registered region. */
static int user_range_ok(uintptr_t up, size_t len)
{
    uintptr_t base = (uintptr_t)g_user_base;

    if (base == 0 || g_user_size == 0)
        return 0;
    if (up < base)
        return 0;

    uintptr_t off = up - base;
    if (off > (uintptr_t)g_user_size)
        return 0;
    if ((uintptr_t)len > (uintptr_t)g_user_size - off)
        return 0;
    return 1;
}

/* The length register carries a 32-bit unsigned count in its low half; the
 * upper half is reserved and must be zero. */
static int parse_length(long field, size_t *out)
{
    uint64_t raw = (uint64_t)field;

    if ((raw >> 32) != 0)
        return -1;

    uint32_t len = (uint32_t)raw;
    if (len < 1)
        return -1;

    *out = (size_t)len;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_STAGE_SIZE:
        return (long)g_count;

    case SYS_LIMIT:
        if (!g_privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > (long)SYS_MAX_STAGING)
            return -SYS_EINVAL;
        g_capacity = (size_t)a0;
        return 0;

    case SYS_PUSH: {
        size_t len;
        if (parse_length(a1, &len) != 0)
            return -SYS_EINVAL;

        uintptr_t up = (uintptr_t)a0;
        if (!user_range_ok(up, len))
            return -SYS_EFAULT;

        if (len > g_capacity - g_count)
            return -SYS_ENOSPC;

        size_t tail = (g_head + g_count) % SYS_MAX_STAGING;
        size_t first = SYS_MAX_STAGING - tail;
        if (first > len)
            first = len;

        memcpy(g_stage + tail, (const void *)up, first);
        if (len > first)
            memcpy(g_stage, (const void *)(up + first), len - first);

        g_count += len;
        return (long)g_count;
    }

    case SYS_POP: {
        size_t len;
        if (parse_length(a1, &len) != 0)
            return -SYS_EINVAL;

        uintptr_t up = (uintptr_t)a0;
        if (!user_range_ok(up, len))
            return -SYS_EFAULT;

        size_t n = (len < g_count) ? len : g_count;
        if (n > 0) {
            size_t first = SYS_MAX_STAGING - g_head;
            if (first > n)
                first = n;

            memcpy((void *)up, g_stage + g_head, first);
            if (n > first)
                memcpy((void *)(up + first), g_stage, n - first);

            g_head = (g_head + n) % SYS_MAX_STAGING;
            g_count -= n;
        }
        return (long)n;
    }

    default:
        return -SYS_EINVAL;
    }
}
