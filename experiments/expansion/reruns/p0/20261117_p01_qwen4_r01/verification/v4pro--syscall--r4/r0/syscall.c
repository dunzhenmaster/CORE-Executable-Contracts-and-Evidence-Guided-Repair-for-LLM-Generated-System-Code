#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* All kernel-side state lives in these statics; no allocator, no threads. */

static unsigned char g_staging[SYS_MAX_STAGING]; /* fixed table, max capacity */
static size_t g_cap = SYS_DEFAULT_STAGING;       /* current staging capacity   */
static size_t g_head = 0;                        /* FIFO head offset           */
static size_t g_count = 0;                       /* staged bytes               */

static unsigned char *g_user_base = NULL;        /* registered user region     */
static size_t g_user_size = 0;

static int g_privileged = 0;                     /* simulated privilege state  */

void sys_init(unsigned char *user_base, size_t user_size) {
    g_user_base = user_base;
    g_user_size = user_size;
    g_cap = SYS_DEFAULT_STAGING;
    g_head = 0;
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

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;
    switch (number) {
    case SYS_PUSH: {
        unsigned long lenreg = (unsigned long)a1;
        if ((lenreg >> 32) != 0 || (lenreg & 0xFFFFFFFFul) == 0)
            return -SYS_EINVAL;
        size_t n = (size_t)(lenreg & 0xFFFFFFFFul);
        if (!user_range_ok(a0, n))
            return -SYS_EFAULT;
        if (n > g_cap - g_count)
            return -SYS_ENOSPC;
        const unsigned char *src =
            g_user_base + ((unsigned long)a0 - (unsigned long)(uintptr_t)g_user_base);
        for (size_t i = 0; i < n; i++)
            g_staging[(g_head + g_count + i) % g_cap] = src[i];
        g_count += n;
        return (long)g_count;
    }
    case SYS_POP: {
        unsigned long lenreg = (unsigned long)a1;
        if ((lenreg >> 32) != 0 || (lenreg & 0xFFFFFFFFul) == 0)
            return -SYS_EINVAL;
        size_t n = (size_t)(lenreg & 0xFFFFFFFFul);
        /* The pointer designates the full requested range; it must be valid
         * regardless of how many bytes are actually staged. */
        if (!user_range_ok(a0, n))
            return -SYS_EFAULT;
        if (n > g_count)
            n = g_count;
        if (n > 0) {
            unsigned char *dst =
                g_user_base + ((unsigned long)a0 - (unsigned long)(uintptr_t)g_user_base);
            for (size_t i = 0; i < n; i++)
                dst[i] = g_staging[(g_head + i) % g_cap];
            g_head = (g_head + n) % g_cap;
            g_count -= n;
            if (g_count == 0)
                g_head = 0;
        }
        return (long)n;
    }
    case SYS_STAGE_SIZE:
        return (long)g_count;
    case SYS_LIMIT: {
        if (!g_privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        size_t newcap = (size_t)a0;
        if (newcap < g_count)
            return -SYS_ENOSPC;
        /* Re-linearize the queued bytes into the new capacity, preserving
         * FIFO order and the staged data. */
        unsigned char tmp[SYS_MAX_STAGING];
        for (size_t i = 0; i < g_count; i++)
            tmp[i] = g_staging[(g_head + i) % g_cap];
        memcpy(g_staging, tmp, g_count);
        g_head = 0;
        g_cap = newcap;
        return 0;
    }
    default:
        return -SYS_EINVAL;
    }
}
