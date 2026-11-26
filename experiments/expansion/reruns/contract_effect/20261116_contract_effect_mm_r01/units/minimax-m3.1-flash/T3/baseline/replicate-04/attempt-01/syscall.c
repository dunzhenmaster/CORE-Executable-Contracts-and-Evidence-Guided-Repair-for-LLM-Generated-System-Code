#include <stdint.h>
#include <string.h>

#include "syscall.h"

static unsigned char g_staging[SYS_MAX_STAGING];

static size_t g_head;       /* offset of the first staged byte in g_staging */
static size_t g_staged;     /* number of staged bytes */
static size_t g_capacity;   /* usable staging capacity in bytes */
static int g_privileged;

static unsigned char *g_user_base;
static size_t g_user_size;

static long err(int code)
{
    return -(long)code;
}

/* The length register holds a 32-bit count in its low half; the upper half is
 * reserved and the count itself must be at least one. */
static long check_length(long a1, uint32_t *out_len)
{
    if (((uint64_t)(unsigned long)a1 >> 32) != 0)
        return err(SYS_EINVAL);
    if ((uint32_t)a1 == 0)
        return err(SYS_EINVAL);
    *out_len = (uint32_t)a1;
    return 0;
}

/* A user pointer is usable only if the whole range it designates lies inside
 * the registered region. */
static long check_user_range(unsigned long addr, uint32_t len)
{
    uintptr_t base, ptr;

    if (g_user_size == 0 || g_user_base == NULL)
        return err(SYS_EFAULT);

    base = (uintptr_t)g_user_base;
    ptr = (uintptr_t)addr;

    if (ptr < base)
        return err(SYS_EFAULT);
    if ((uint64_t)len > (uint64_t)(g_user_size - (size_t)(ptr - base)))
        return err(SYS_EFAULT);
    return 0;
}

static void compact_staging(void)
{
    if (g_head == 0)
        return;
    if (g_staged > 0)
        memmove(g_staging, g_staging + g_head, g_staged);
    g_head = 0;
}

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;
    g_head = 0;
    g_staged = 0;
    g_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    uint32_t len = 0;
    long rc;

    (void)a2;

    switch (number) {
    case SYS_PUSH:
        rc = check_length(a1, &len);
        if (rc < 0)
            return rc;
        rc = check_user_range((unsigned long)a0, len);
        if (rc < 0)
            return rc;
        if ((uint64_t)g_staged + len > (uint64_t)g_capacity)
            return err(SYS_ENOSPC);
        compact_staging();
        if (g_head + g_staged + len > SYS_MAX_STAGING)
            return err(SYS_ENOSPC);
        memcpy(g_staging + g_head + g_staged, (const void *)(uintptr_t)a0, len);
        g_staged += len;
        return (long)g_staged;

    case SYS_POP: {
        size_t n;

        rc = check_length(a1, &len);
        if (rc < 0)
            return rc;
        rc = check_user_range((unsigned long)a0, len);
        if (rc < 0)
            return rc;
        n = (g_staged < (size_t)len) ? g_staged : (size_t)len;
        if (n > 0)
            memcpy((void *)(uintptr_t)a0, g_staging + g_head, n);
        g_head += n;
        g_staged -= n;
        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)g_staged;

    case SYS_LIMIT:
        if (!g_privileged)
            return err(SYS_EPERM);
        if (a0 < 1 || a0 > (long)SYS_MAX_STAGING)
            return err(SYS_EINVAL);
        g_capacity = (size_t)a0;
        return 0;

    default:
        return err(SYS_EINVAL);
    }
}
