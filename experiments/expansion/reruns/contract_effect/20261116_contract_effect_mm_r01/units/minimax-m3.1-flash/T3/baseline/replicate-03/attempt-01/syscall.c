#include "syscall.h"

#include <stdint.h>

#define SYS_STAGING_BYTES SYS_MAX_STAGING

static unsigned char g_stage[SYS_STAGING_BYTES];

static unsigned char *g_user_base;
static size_t g_user_size;

static size_t g_head;   /* index of the first staged byte */
static size_t g_count;  /* number of staged bytes */
static size_t g_limit;  /* current staging capacity */

static int g_privileged;

static int user_range_ok(const unsigned char *p, size_t len)
{
    uintptr_t base;
    uintptr_t addr;
    size_t off;

    if (p == NULL || len == 0)
        return 0;

    base = (uintptr_t)g_user_base;
    addr = (uintptr_t)p;
    if (addr < base)
        return 0;

    off = (size_t)(addr - base);
    if (off > g_user_size)
        return 0;

    return len <= g_user_size - off;
}

static int length_field_ok(long a1, size_t *out_len)
{
    uint64_t reg = (uint64_t)a1;

    if ((reg >> 32) != 0)
        return 0;

    *out_len = (size_t)(reg & 0xFFFFFFFFu);
    return *out_len >= 1;
}

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;

    g_head = 0;
    g_count = 0;
    g_limit = SYS_DEFAULT_STAGING;

    for (size_t i = 0; i < SYS_STAGING_BYTES; i++)
        g_stage[i] = 0;
}

void sys_env_set_privileged(int on)
{
    g_privileged = (on != 0);
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        size_t len;
        unsigned char *ptr;

        if (!length_field_ok(a1, &len))
            return -SYS_EINVAL;

        ptr = (unsigned char *)(uintptr_t)a0;
        if (!user_range_ok(ptr, len))
            return -SYS_EFAULT;

        if (g_count + len > g_limit)
            return -SYS_ENOSPC;

        for (size_t i = 0; i < len; i++)
            g_stage[(g_head + g_count + i) % SYS_STAGING_BYTES] = ptr[i];

        g_count += len;
        return (long)g_count;
    }

    case SYS_POP: {
        size_t len;
        size_t n;
        unsigned char *ptr;

        if (!length_field_ok(a1, &len))
            return -SYS_EINVAL;

        ptr = (unsigned char *)(uintptr_t)a0;
        if (!user_range_ok(ptr, len))
            return -SYS_EFAULT;

        n = (g_count < len) ? g_count : len;

        for (size_t i = 0; i < n; i++)
            ptr[i] = g_stage[(g_head + i) % SYS_STAGING_BYTES];

        g_head = (g_head + n) % SYS_STAGING_BYTES;
        g_count -= n;

        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)g_count;

    case SYS_LIMIT: {
        uint64_t cap;

        if (!g_privileged)
            return -SYS_EPERM;

        cap = (uint64_t)a0;
        if (cap < 1 || cap > SYS_MAX_STAGING)
            return -SYS_EINVAL;

        g_limit = (size_t)cap;
        return 0;
    }

    default:
        return -SYS_EINVAL;
    }
}
