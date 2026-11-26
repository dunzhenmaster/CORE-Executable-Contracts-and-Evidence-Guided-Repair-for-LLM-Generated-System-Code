/*
 * Simulated syscall layer over an explicit user address space.
 *
 * All state lives in file-scope statics owned by the layer: the registered
 * user region, the ambient privilege flag, and the kernel-side staging queue
 * (capacity + byte count) backed by a fixed static buffer of SYS_MAX_STAGING
 * bytes. No dynamic allocation and no threads are used.
 */

#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* --- state -------------------------------------------------------------- */

static uintptr_t g_user_base;      /* first byte of the registered region   */
static size_t    g_user_size;      /* size of the registered region         */

static int       g_privileged;     /* simulated ambient privilege state      */
static size_t    g_capacity;       /* current staging capacity               */
static size_t    g_staged;         /* number of bytes currently staged       */

static unsigned char g_stage[SYS_MAX_STAGING];  /* the staging buffer        */

/* --- helpers ------------------------------------------------------------ */

/*
 * Decode the reserved length register: the low 32 bits carry the length, the
 * upper half is reserved and must be zero.
 * Returns 0 on a malformed register, 1 (and stores the length) otherwise.
 */
static int decode_len(long reg, size_t *out)
{
    if ((unsigned long)reg >> 32 != 0UL)
        return 0;
    *out = (size_t)(unsigned int)((unsigned long)reg & 0xFFFFFFFFUL);
    return 1;
}

/*
 * A raw address is usable as a user pointer only when it lies inside the
 * registered region and the whole range [addr, addr + len) it designates also
 * lies inside that region. Overflow is impossible: the subtraction happens
 * only after the address is known to be inside the region. Even an empty range
 * (len == 0) must start at a byte the user actually owns, so an address outside
 * the region - including NULL - is never usable.
 */
static int user_range_ok(long addr, size_t len)
{
    uintptr_t p = (uintptr_t)addr;
    uintptr_t off;

    if (g_user_base == 0 || g_user_size == 0)
        return 0;
    if (p < g_user_base || p - g_user_base >= (uintptr_t)g_user_size)
        return 0;

    off = p - g_user_base;
    if ((uintptr_t)len > (uintptr_t)g_user_size - off)
        return 0;
    return 1;
}

/* --- public API --------------------------------------------------------- */

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = (uintptr_t)user_base;
    g_user_size = user_size;

    /* reset the staging state */
    g_capacity = (size_t)SYS_DEFAULT_STAGING;
    g_staged   = 0;
}

void sys_env_set_privileged(int on)
{
    g_privileged = (on != 0);
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;  /* no call number uses the third argument */

    switch (number) {
    case SYS_PUSH: {
        size_t len;

        if (!decode_len(a1, &len))
            return -(long)SYS_EINVAL;
        if (!user_range_ok(a0, len))
            return -(long)SYS_EFAULT;
        if (len > g_capacity - g_staged)
            return -(long)SYS_ENOSPC;

        if (len != 0)
            memmove(g_stage + g_staged, (const void *)(uintptr_t)a0, len);
        g_staged += len;
        return (long)g_staged;
    }

    case SYS_POP: {
        size_t len, n;

        if (!decode_len(a1, &len))
            return -(long)SYS_EINVAL;

        /*
         * POP removes "up to" len bytes, so it is the range that will really
         * be written - not the requested length - that has to be usable.
         */
        n = (len < g_staged) ? len : g_staged;
        if (!user_range_ok(a0, n))
            return -(long)SYS_EFAULT;

        if (n != 0) {
            memmove((void *)(uintptr_t)a0, g_stage, n);
            g_staged -= n;
            if (g_staged != 0)
                memmove(g_stage, g_stage + n, g_staged);
        }
        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)g_staged;

    case SYS_LIMIT: {
        size_t cap;

        if (!g_privileged)
            return -(long)SYS_EPERM;

        /* the new capacity must be a valid, representable size */
        if (a0 < 0 || (unsigned long)a0 > (unsigned long)SYS_MAX_STAGING)
            return -(long)SYS_EINVAL;

        cap = (size_t)(unsigned long)a0;
        /* cannot shrink below what is already staged */
        if (cap < g_staged)
            return -(long)SYS_EINVAL;

        g_capacity = cap;
        return 0;
    }

    default:
        return -(long)SYS_EINVAL;
    }
}
