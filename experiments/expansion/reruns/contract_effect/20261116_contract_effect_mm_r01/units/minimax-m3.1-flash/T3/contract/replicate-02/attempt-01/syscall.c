#include "syscall.h"

#include <stdint.h>

/* Kernel-side state. The staging buffer is fixed size; only the first
 * `capacity` bytes are usable. */
static unsigned char g_staging[SYS_MAX_STAGING];
static size_t g_staged;          /* number of bytes currently staged */
static size_t g_capacity;        /* usable bytes of the staging buffer */

static unsigned char *g_user_base;
static size_t g_user_size;

static int g_privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_staged = 0;
    g_capacity = SYS_DEFAULT_STAGING;
    g_user_base = user_base;
    g_user_size = user_size;
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

/* A user pointer is usable only if the whole [ptr, ptr+len) range lies inside
 * the registered region. */
static int range_in_region(uintptr_t ptr, size_t len)
{
    uintptr_t base;

    if (g_user_base == NULL || g_user_size == 0)
        return 0;

    base = (uintptr_t)g_user_base;
    if (ptr < base)
        return 0;

    uintptr_t off = ptr - base;
    if (off > g_user_size)
        return 0;

    return (g_user_size - (size_t)off) >= len;
}

/* The length register carries a 32-bit unsigned value in its low half; the
 * upper half is reserved and must be zero. */
static int decode_length(long field, size_t *out_len)
{
    unsigned long long raw = (unsigned long long)field;

    if (raw > 0xFFFFFFFFULL)
        return -SYS_EINVAL;

    size_t len = (size_t)(raw & 0xFFFFFFFFULL);
    if (len == 0)
        return -SYS_EINVAL;

    *out_len = len;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        size_t len;
        int rc = decode_length(a1, &len);
        if (rc != 0)
            return rc;

        if (!range_in_region((uintptr_t)a0, len))
            return -SYS_EFAULT;

        if (len > g_capacity - g_staged)
            return -SYS_ENOSPC;

        for (size_t i = 0; i < len; i++)
            g_staging[g_staged + i] = *((const unsigned char *)(uintptr_t)a0 + i);

        g_staged += len;
        return (long)g_staged;
    }

    case SYS_POP: {
        size_t len;
        int rc = decode_length(a1, &len);
        if (rc != 0)
            return rc;

        if (!range_in_region((uintptr_t)a0, len))
            return -SYS_EFAULT;

        if (g_staged == 0)
            return 0;

        size_t n = (len < g_staged) ? len : g_staged;
        unsigned char *dst = (unsigned char *)(uintptr_t)a0;

        for (size_t i = 0; i < n; i++)
            dst[i] = g_staging[i];

        for (size_t i = n; i < g_staged; i++)
            g_staging[i - n] = g_staging[i];

        g_staged -= n;
        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)g_staged;

    case SYS_LIMIT: {
        if (!g_privileged)
            return -SYS_EPERM;

        if (a0 < 1 || a0 > (long)SYS_MAX_STAGING)
            return -SYS_EINVAL;

        size_t new_capacity = (size_t)a0;
        if (new_capacity < g_staged)
            return -SYS_EINVAL;

        g_capacity = new_capacity;
        return 0;
    }

    default:
        return -SYS_EINVAL;
    }
}
