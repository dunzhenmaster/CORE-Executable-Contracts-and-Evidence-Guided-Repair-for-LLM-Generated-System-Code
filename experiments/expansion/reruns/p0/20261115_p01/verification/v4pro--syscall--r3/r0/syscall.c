#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* All layer state lives in these statics. */

static unsigned char *g_user_base;   /* start of the registered user region */
static size_t          g_user_size;  /* size of the registered user region  */
static int             g_priv;       /* simulated privilege state           */

static unsigned char g_stage[SYS_MAX_STAGING]; /* kernel-side staging buffer */
static size_t        g_stage_len;               /* staged byte count         */
static size_t        g_stage_head;              /* head index (FIFO queue)   */
static size_t        g_stage_cap;               /* current staging capacity  */

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;
    g_priv = 0;
    g_stage_len = 0;
    g_stage_head = 0;
    g_stage_cap = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    g_priv = (on != 0);
}

/* True if [p, p+len) lies entirely inside the registered user region. */
static int user_range_ok(uintptr_t p, size_t len)
{
    uintptr_t base = (uintptr_t)g_user_base;

    if (p < base)
        return 0;
    if (p - base > g_user_size)
        return 0;
    if (len > g_user_size - (p - base))
        return 0;
    return 1;
}

/*
 * Decode the length register of SYS_PUSH/SYS_POP: a 32-bit unsigned value in
 * the low half, at least 1, upper half all zero.  Returns the length, or -1
 * when the register violates either rule.
 */
static long decode_length(long a1)
{
    if (((unsigned long)a1 >> 32) != 0)
        return -1;
    unsigned long len = (unsigned long)(unsigned int)a1;
    if (len == 0)
        return -1;
    return (long)len;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        long len = decode_length(a1);
        if (len < 0)
            return -SYS_EINVAL;
        if (!user_range_ok((uintptr_t)a0, (size_t)len))
            return -SYS_EFAULT;
        if (g_stage_len > g_stage_cap ||
            (size_t)len > g_stage_cap - g_stage_len)
            return -SYS_ENOSPC;

        /* Append at the tail of the circular queue. */
        const unsigned char *src = (const unsigned char *)(uintptr_t)a0;
        size_t tail = (g_stage_head + g_stage_len) % SYS_MAX_STAGING;
        size_t first = SYS_MAX_STAGING - tail;
        if (first > (size_t)len)
            first = (size_t)len;
        memcpy(g_stage + tail, src, first);
        if ((size_t)len > first)
            memcpy(g_stage, src + first, (size_t)len - first);
        g_stage_len += (size_t)len;
        return (long)g_stage_len;
    }

    case SYS_POP: {
        long len = decode_length(a1);
        if (len < 0)
            return -SYS_EINVAL;
        if (!user_range_ok((uintptr_t)a0, (size_t)len))
            return -SYS_EFAULT;

        /* Remove up to `len` bytes from the head. */
        size_t n = (size_t)len;
        if (n > g_stage_len)
            n = g_stage_len;
        unsigned char *dst = (unsigned char *)(uintptr_t)a0;
        size_t first = SYS_MAX_STAGING - g_stage_head;
        if (first > n)
            first = n;
        memcpy(dst, g_stage + g_stage_head, first);
        if (n > first)
            memcpy(dst + first, g_stage, n - first);
        g_stage_head = (g_stage_head + n) % SYS_MAX_STAGING;
        g_stage_len -= n;
        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)g_stage_len;

    case SYS_LIMIT: {
        if (!g_priv)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        /*
         * A capacity below the number of bytes already staged would make the
         * staged count exceed the staging capacity; reject it and leave the
         * current capacity in place.
         */
        if ((size_t)a0 < g_stage_len)
            return -SYS_EINVAL;
        g_stage_cap = (size_t)a0;
        return 0;
    }

    default:
        return -SYS_EINVAL;
    }
}
