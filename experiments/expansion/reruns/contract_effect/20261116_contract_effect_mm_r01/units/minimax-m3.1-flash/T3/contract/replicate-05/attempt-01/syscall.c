#include "syscall.h"

#include <stdint.h>

static unsigned char g_staging[SYS_MAX_STAGING];
static size_t g_staged;
static size_t g_capacity = SYS_DEFAULT_STAGING;

static unsigned char *g_user_base;
static size_t g_user_size;
static int g_privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;
    g_staged = 0;
    g_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

/* The length register is a 32-bit unsigned value in the low half of the
 * 64-bit argument word; the upper half is reserved and must be zero. */
static int length_field(long a1, uint32_t *out)
{
    unsigned long raw = (unsigned long)a1;

    if ((raw >> 32) != 0UL) {
        return 0;
    }
    *out = (uint32_t)raw;
    return *out != 0U;
}

/* The whole [p, p+len) range must lie inside the registered region. */
static int range_valid(uintptr_t p, uintptr_t len)
{
    uintptr_t base, size, off;

    if (g_user_base == NULL || g_user_size == 0) {
        return 0;
    }
    base = (uintptr_t)(void *)g_user_base;
    size = (uintptr_t)g_user_size;

    if (p < base) {
        return 0;
    }
    off = p - base;
    if (off > size) {
        return 0;
    }
    /* off <= size and len <= size - off keep the end inside the region
     * without ever computing an overflowing p + len. */
    return len <= (size - off);
}

static void copy_to_staging(const unsigned char *src, size_t len)
{
    size_t i;

    for (i = 0; i < len; i++) {
        g_staging[g_staged + i] = src[i];
    }
    g_staged += len;
}

static void copy_from_staging(unsigned char *dst, size_t len)
{
    size_t i;

    for (i = 0; i < len; i++) {
        dst[i] = g_staging[i];
    }
    for (i = 0; i + len < g_staged; i++) {
        g_staging[i] = g_staging[i + len];
    }
    g_staged -= len;
}

long sys_call(long number, long a0, long a1, long a2)
{
    uint32_t length;
    uintptr_t ptr;
    size_t n;

    (void)a2;

    switch (number) {
    case SYS_PUSH:
        if (!length_field(a1, &length)) {
            return -SYS_EINVAL;
        }
        ptr = (uintptr_t)a0;
        if (!range_valid(ptr, (uintptr_t)length)) {
            return -SYS_EFAULT;
        }
        if ((size_t)length > g_capacity - g_staged) {
            return -SYS_ENOSPC;
        }
        copy_to_staging(g_user_base + (ptr - (uintptr_t)(void *)g_user_base),
                        (size_t)length);
        return (long)g_staged;

    case SYS_POP:
        if (!length_field(a1, &length)) {
            return -SYS_EINVAL;
        }
        ptr = (uintptr_t)a0;
        if (!range_valid(ptr, (uintptr_t)length)) {
            return -SYS_EFAULT;
        }
        if (g_staged == 0) {
            return 0;
        }
        n = ((size_t)length < g_staged) ? (size_t)length : g_staged;
        copy_from_staging(g_user_base + (ptr - (uintptr_t)(void *)g_user_base),
                          n);
        return (long)n;

    case SYS_STAGE_SIZE:
        return (long)g_staged;

    case SYS_LIMIT:
        if (!g_privileged) {
            return -SYS_EPERM;
        }
        if (a0 < 1 || a0 > (long)SYS_MAX_STAGING) {
            return -SYS_EINVAL;
        }
        if ((size_t)a0 < g_staged) {
            return -SYS_EINVAL;
        }
        g_capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
