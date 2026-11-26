/*
 * Simulated syscall layer over an explicit user address space.
 *
 * All state lives in statics owned by the layer.  No dynamic allocation and no
 * threads are used; only the staging buffer and the caller-registered user
 * region are ever touched.
 */

#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* ----- registered user region ------------------------------------------- */

static unsigned char *g_user_base;
static size_t         g_user_size;

/* ----- kernel side staging buffer --------------------------------------- */

static unsigned char g_staging[SYS_MAX_STAGING];

/* Number of valid bytes held at the head of g_staging.  The buffer behaves as
 * a byte queue: SYS_PUSH appends at the tail, SYS_POP drains from the head, so
 * bytes come back out in the order they were pushed in. */
static size_t g_staged;
static size_t g_capacity;
static int    g_privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base  = user_base;
    g_user_size  = user_size;
    g_staged     = 0;
    g_capacity   = SYS_DEFAULT_STAGING;
    g_privileged = 0;
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

/*
 * A raw address is a user pointer only if the whole byte range it designates
 * lies inside the registered region.  An empty range touches nothing and is
 * therefore accepted vacuously.  The containment test is written with
 * subtraction so that a huge (possibly wrapping) addr+len cannot pass.
 */
static int user_range_ok(uintptr_t addr, size_t len)
{
    uintptr_t base;
    uintptr_t end;

    if (len == 0)
        return 1;
    if (g_user_base == NULL)
        return 0;

    base = (uintptr_t)g_user_base;
    end  = base + (uintptr_t)g_user_size;

    if (addr < base || addr >= end)
        return 0;
    if (len > (size_t)(end - addr))
        return 0;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {

    case SYS_PUSH: {
        uintptr_t ptr = (uintptr_t)a0;
        size_t    len = (size_t)(uint32_t)a1;   /* length is 32-bit, low half */

        if (!user_range_ok(ptr, len))
            return -SYS_EFAULT;
        /* g_capacity and g_staged are only ever compared this way, so a
         * capacity lowered below the current size can never underflow. */
        if (len > 0 && (g_staged >= g_capacity || len > g_capacity - g_staged))
            return -SYS_ENOSPC;

        if (len > 0)
            memcpy(g_staging + g_staged, (const void *)ptr, len);
        g_staged += len;
        return (long)g_staged;
    }

    case SYS_POP: {
        uintptr_t ptr = (uintptr_t)a0;
        size_t    len = (size_t)(uint32_t)a1;
        size_t    n;

        if (!user_range_ok(ptr, len))
            return -SYS_EFAULT;

        n = (len < g_staged) ? len : g_staged;  /* remove at most staged bytes */
        if (n > 0) {
            memcpy((void *)ptr, g_staging, n);
            memmove(g_staging, g_staging + n, g_staged - n);
        }
        g_staged -= n;
        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)g_staged;

    case SYS_LIMIT:
        if (!g_privileged)
            return -SYS_EPERM;
        if (a0 < 0 || a0 > (long)SYS_MAX_STAGING)
            return -SYS_EINVAL;
        g_capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;                     /* unknown call number */
    }
}
