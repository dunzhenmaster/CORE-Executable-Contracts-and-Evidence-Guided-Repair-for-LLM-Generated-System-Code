#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* All kernel-side state lives in these statics; no allocator, no threads. */

static unsigned char g_staging[SYS_MAX_STAGING]; /* fixed table, max capacity */
static size_t g_cap = SYS_DEFAULT_STAGING;       /* current staging capacity   */
static size_t g_count = 0;                       /* staged bytes               */

/* Staged bytes always occupy g_staging[0 .. g_count) in FIFO order: index 0
 * is the oldest byte. Keeping the queue linear (instead of a ring indexed
 * modulo the current capacity) means a capacity change via SYS_LIMIT never
 * invalidates the layout of already-staged bytes. */

static unsigned char *g_user_base = NULL;        /* registered user region     */
static size_t g_user_size = 0;

static int g_privileged = 0;                     /* simulated privilege state  */

void sys_init(unsigned char *user_base, size_t user_size) {
    g_user_base = user_base;
    g_user_size = user_size;
    g_cap = SYS_DEFAULT_STAGING;
    g_count = 0;
    g_privileged = 0;
}

void sys_env_set_privileged(int on) {
    g_privileged = (on != 0);
}

/* Does the whole range [ptr, ptr + len) lie inside the registered region? */
static int user_range_ok(long ptr, size_t len) {
    unsigned long p = (unsigned long)ptr;
    unsigned long base = (unsigned long)(uintptr_t)g_user_base;
    if (p < base)
        return 0;
    unsigned long off = p - base;
    if (off > g_user_size)
        return 0;
    return len <= g_user_size - off;
}

/* Validate the length field ABI: a 32-bit unsigned value in the low half,
 * upper half reserved and must be zero, value must be at least 1. On success
 * stores the length in *out and returns 0; otherwise returns -SYS_EINVAL. */
static int length_field_ok(long a1, size_t *out) {
    unsigned long lenreg = (unsigned long)a1;
    if ((lenreg >> 32) != 0 || (lenreg & 0xFFFFFFFFul) == 0)
        return -SYS_EINVAL;
    *out = (size_t)(lenreg & 0xFFFFFFFFul);
    return 0;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;
    switch (number) {
    case SYS_PUSH: {
        size_t n;
        if (length_field_ok(a1, &n) != 0)
            return -SYS_EINVAL;
        if (!user_range_ok(a0, n))
            return -SYS_EFAULT;
        if (n > g_cap - g_count)
            return -SYS_ENOSPC;
        const unsigned char *src =
            g_user_base + ((unsigned long)a0 - (unsigned long)(uintptr_t)g_user_base);
        memcpy(g_staging + g_count, src, n);
        g_count += n;
        return (long)g_count;
    }
    case SYS_POP: {
        size_t n;
        if (length_field_ok(a1, &n) != 0)
            return -SYS_EINVAL;
        /* The full requested range [a0, a0+n) must be valid, regardless of
         * how many bytes are staged; validate before clamping or the
         * empty-queue short-circuit. */
        if (!user_range_ok(a0, n))
            return -SYS_EFAULT;
        if (g_count == 0)
            return 0;
        size_t take = n < g_count ? n : g_count;
        unsigned char *dst =
            g_user_base + ((unsigned long)a0 - (unsigned long)(uintptr_t)g_user_base);
        memcpy(dst, g_staging, take);
        g_count -= take;
        if (g_count > 0)
            memmove(g_staging, g_staging + take, g_count);
        return (long)take;
    }
    case SYS_STAGE_SIZE:
        return (long)g_count;
    case SYS_LIMIT: {
        if (!g_privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING || (size_t)a0 < g_count)
            return -SYS_EINVAL;
        /* Only the capacity changes; staged bytes stay valid because the
         * queue is linear and the new capacity is >= g_count. */
        g_cap = (size_t)a0;
        return 0;
    }
    default:
        return -SYS_EINVAL;
    }
}