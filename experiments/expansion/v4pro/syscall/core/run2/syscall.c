#include "syscall.h"

#include <stdint.h>
#include <string.h>

/*
 * Kernel-side state.  Everything lives in these statics; the layer never
 * calls the system allocator, never creates threads, and only ever touches
 * the staging buffer below and the user region registered via sys_init().
 */
static unsigned char g_staging[SYS_MAX_STAGING];
static size_t g_staged;                          /* bytes currently staged */
static size_t g_capacity = SYS_DEFAULT_STAGING;  /* current staging capacity */

static unsigned char *g_user_base;               /* registered user region */
static size_t g_user_size;

static int g_privileged;                         /* simulated environment bit */

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;
    g_staged = 0;
    g_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    g_privileged = on;
}

/*
 * A raw address designates a valid user pointer only if the WHOLE
 * [ptr, ptr+len) interval lies inside the registered region.  len is
 * always >= 1 when this is called.  Overflow-safe: comparisons are done
 * in uintptr_t without ever forming base+size.
 */
static int user_range_ok(const unsigned char *ptr, size_t len)
{
    uintptr_t start, base, end;

    if (g_user_base == NULL || g_user_size == 0)
        return 0;

    start = (uintptr_t)ptr;
    base = (uintptr_t)g_user_base;
    if (start < base)
        return 0;
    end = start + len;
    if (end < start)               /* a0 + length wrapped around */
        return 0;
    if (end - base > g_user_size)  /* runs past the region end */
        return 0;
    return 1;
}

/*
 * The length register carries a 32-bit unsigned value in its low half;
 * the upper half is reserved and must be zero, and the length must be at
 * least 1.  Returns the validated length, or -1 if the register violates
 * the ABI.
 */
static long valid_len(long a1)
{
    if ((a1 & ~0xFFFFFFFFL) != 0)
        return -1;
    if ((a1 & 0xFFFFFFFFL) == 0)
        return -1;
    return (long)(a1 & 0xFFFFFFFFL);
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        long len = valid_len(a1);
        size_t n;

        if (len < 0)
            return -SYS_EINVAL;
        n = (size_t)len;
        if (!user_range_ok((const unsigned char *)(uintptr_t)a0, n))
            return -SYS_EFAULT;
        if (n > g_capacity - g_staged)
            return -SYS_ENOSPC;
        memcpy(g_staging + g_staged, (const void *)(uintptr_t)a0, n);
        g_staged += n;
        return (long)g_staged;
    }

    case SYS_POP: {
        long len = valid_len(a1);
        size_t n, take;

        if (len < 0)
            return -SYS_EINVAL;
        n = (size_t)len;
        if (!user_range_ok((const unsigned char *)(uintptr_t)a0, n))
            return -SYS_EFAULT;
        if (g_staged == 0)
            return 0;              /* like read() on an empty queue */
        take = g_staged < n ? g_staged : n;
        memcpy((void *)(uintptr_t)a0, g_staging, take);
        if (g_staged > take)
            memmove(g_staging, g_staging + take, g_staged - take);
        g_staged -= take;
        return (long)take;
    }

    case SYS_STAGE_SIZE:
        return (long)g_staged;

    case SYS_LIMIT:
        if (!g_privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        if ((size_t)a0 < g_staged)
            return -SYS_EINVAL;
        g_capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
