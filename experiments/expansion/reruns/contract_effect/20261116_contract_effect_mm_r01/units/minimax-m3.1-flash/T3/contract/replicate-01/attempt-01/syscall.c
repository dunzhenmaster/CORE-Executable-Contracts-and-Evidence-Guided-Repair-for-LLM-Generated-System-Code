#include "syscall.h"

#include <stdint.h>

/* Registered user region. */
static unsigned char *g_user_base;
static size_t g_user_size;

/* Kernel-side staging queue. */
static unsigned char g_stage[SYS_MAX_STAGING];
static size_t g_staged;
static size_t g_capacity;

/* Simulated ambient privilege state (environment, not part of the ABI). */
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

/* The length register holds a 32-bit unsigned count in its low half; the
 * reserved upper half must be zero and the count must be at least 1. */
static int length_field(long a1, unsigned long *out_len)
{
    unsigned long v = (unsigned long)a1;

    if (v > 0xFFFFFFFFUL) {
        return 0;
    }
    if (v == 0UL) {
        return 0;
    }
    *out_len = v;
    return 1;
}

/* A user pointer is usable only if the whole [ptr, ptr+len) range lies inside
 * the registered region. */
static int user_range_ok(unsigned long ptr, unsigned long len)
{
    unsigned long base;
    unsigned long size;
    unsigned long off;

    if (g_user_base == NULL || g_user_size == 0UL) {
        return 0;
    }

    base = (unsigned long)(uintptr_t)g_user_base;
    size = (unsigned long)g_user_size;

    if (ptr < base) {
        return 0;
    }
    off = ptr - base;
    if (off > size) {
        return 0;
    }
    if (len > size - off) {
        return 0;
    }
    return 1;
}

long sys_call(long number, long a0, long a1, long a2)
{
    unsigned long len;
    unsigned long ptr;

    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        if (!length_field(a1, &len)) {
            return -SYS_EINVAL;
        }
        ptr = (unsigned long)(uintptr_t)a0;
        if (!user_range_ok(ptr, len)) {
            return -SYS_EFAULT;
        }
        if (len > (unsigned long)(g_capacity - g_staged)) {
            return -SYS_ENOSPC;
        }
        {
            unsigned long i;
            const unsigned char *src = (const unsigned char *)ptr;
            for (i = 0; i < len; i++) {
                g_stage[g_staged + i] = src[i];
            }
        }
        g_staged += len;
        return (long)g_staged;
    }

    case SYS_POP: {
        unsigned long n;
        unsigned long i;
        unsigned char *dst;

        if (!length_field(a1, &len)) {
            return -SYS_EINVAL;
        }
        ptr = (unsigned long)(uintptr_t)a0;
        if (!user_range_ok(ptr, len)) {
            return -SYS_EFAULT;
        }
        if (g_staged == 0UL) {
            return 0;
        }

        n = (len < (unsigned long)g_staged) ? len : (unsigned long)g_staged;
        dst = (unsigned char *)ptr;
        for (i = 0; i < n; i++) {
            dst[i] = g_stage[i];
        }
        for (i = n; i < (unsigned long)g_staged; i++) {
            g_stage[i - n] = g_stage[i];
        }
        g_staged -= n;
        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)g_staged;

    case SYS_LIMIT: {
        if (!g_privileged) {
            return -SYS_EPERM;
        }
        if (a0 < 1L || a0 > (long)SYS_MAX_STAGING) {
            return -SYS_EINVAL;
        }
        if ((unsigned long)a0 < (unsigned long)g_staged) {
            return -SYS_EINVAL;
        }
        g_capacity = (size_t)a0;
        return 0;
    }

    default:
        return -SYS_EINVAL;
    }
}
