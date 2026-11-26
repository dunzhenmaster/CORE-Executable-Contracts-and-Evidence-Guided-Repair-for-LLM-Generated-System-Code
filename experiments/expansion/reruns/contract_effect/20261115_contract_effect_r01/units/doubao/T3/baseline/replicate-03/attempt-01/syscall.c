#include <stdint.h>
#include <string.h>

#include "syscall.h"

/*
 * Self-contained simulation of the syscall layer declared in syscall.h.
 *
 * All state lives in file-scope statics.  The staging area is a fixed-size
 * byte queue kept compacted at the front of `g_staging` (valid bytes always
 * occupy g_staging[0 .. g_count-1]), so changing the capacity via SYS_LIMIT
 * can never leave a head/tail index outside the new capacity.
 */

/* Registered user address space. */
static unsigned char *g_user_base;
static size_t         g_user_size;

/* Simulated ambient privilege state. */
static int            g_privileged;

/* Kernel-side staging queue and its bookkeeping. */
static unsigned char  g_staging[SYS_MAX_STAGING];
static size_t         g_cap;    /* current staging capacity              */
static size_t         g_count;  /* number of bytes currently staged      */

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;
    g_privileged = 0;
    g_cap = SYS_DEFAULT_STAGING;
    g_count = 0;
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

/*
 * A raw address designates a user pointer only when the whole range
 * [addr, addr+len) lies inside the registered region.  The arithmetic is
 * done in uintptr_t so that a wrap-around address cannot sneak through.
 */
static int user_range_ok(long addr, size_t len)
{
    uintptr_t base;
    uintptr_t end;
    uintptr_t p;

    if (g_user_base == NULL)
        return 0;

    base = (uintptr_t)g_user_base;
    end = base + g_user_size;
    p = (uintptr_t)addr;

    if (p < base || p > end)
        return 0;

    /* p <= end, so end - p cannot underflow. */
    if (len > (size_t)(end - p))
        return 0;

    return 1;
}

/*
 * Decode the length register of SYS_PUSH/SYS_POP: the low 32 bits carry a
 * uint32 length that must be at least 1, and the upper 32 bits must be zero.
 * Returns 0 and stores the length on success, otherwise -SYS_EINVAL.
 */
static long decode_length(long a1, size_t *out_len)
{
    uint64_t reg = (uint64_t)a1;
    uint32_t low = (uint32_t)reg;

    if ((reg >> 32) != 0U || low == 0U)
        return -SYS_EINVAL;

    *out_len = (size_t)low;
    return 0;
}

static long do_push(long a0, long a1)
{
    size_t len;
    long err;
    const unsigned char *src;

    err = decode_length(a1, &len);
    if (err != 0)
        return err;

    if (!user_range_ok(a0, len))
        return -SYS_EFAULT;

    /* g_count <= g_cap is an invariant, so g_cap - g_count cannot underflow. */
    if (len > g_cap - g_count)
        return -SYS_ENOSPC;

    src = (const unsigned char *)(uintptr_t)a0;
    memcpy(g_staging + g_count, src, len);
    g_count += len;

    return (long)g_count;
}

static long do_pop(long a0, long a1)
{
    size_t len;
    size_t n;
    long err;
    unsigned char *dst;

    err = decode_length(a1, &len);
    if (err != 0)
        return err;

    if (!user_range_ok(a0, len))
        return -SYS_EFAULT;

    /* Remove up to `len` bytes from the head; fewer may be available. */
    n = (len < g_count) ? len : g_count;
    if (n != 0U) {
        dst = (unsigned char *)(uintptr_t)a0;
        memcpy(dst, g_staging, n);
        g_count -= n;
        /* Keep the remaining queued bytes compacted at the front. */
        if (g_count != 0U)
            memmove(g_staging, g_staging + n, g_count);
    }

    return (long)n;
}

static long do_limit(long a0)
{
    long new_cap = a0;

    /* Permission is checked before the argument, as a kernel would. */
    if (!g_privileged)
        return -SYS_EPERM;

    if (new_cap < 1 || new_cap > (long)SYS_MAX_STAGING)
        return -SYS_EINVAL;

    /* The queue must still fit inside the requested capacity. */
    if (g_count > (size_t)new_cap)
        return -SYS_ENOSPC;

    g_cap = (size_t)new_cap;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2; /* reserved, unused by every current call */

    switch (number) {
    case SYS_PUSH:
        return do_push(a0, a1);
    case SYS_POP:
        return do_pop(a0, a1);
    case SYS_STAGE_SIZE:
        return (long)g_count;
    case SYS_LIMIT:
        return do_limit(a0);
    default:
        return -SYS_EINVAL;
    }
}
