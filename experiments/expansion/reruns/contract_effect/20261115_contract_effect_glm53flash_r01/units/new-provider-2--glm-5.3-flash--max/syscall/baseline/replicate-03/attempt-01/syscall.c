/*
 * Simulated syscall layer over an explicit user address space.
 *
 * All accounting lives in the statics below: one kernel-side staging queue
 * (a circular byte buffer) plus a description of the caller-registered user
 * region. No system allocator, no threads, no signals: fixed tables only.
 */

#include <stdint.h>

#include "syscall.h"

/* Kernel-side staging queue. */
static unsigned char g_stage[SYS_MAX_STAGING];
static size_t g_cap;                 /* current capacity in bytes       */
static size_t g_head;                /* index of the oldest staged byte */
static size_t g_count;               /* bytes currently staged          */

/* The registered user address space. */
static unsigned char *g_user_base;
static size_t g_user_size;

/* Simulated ambient privilege state (environment, not part of the ABI). */
static int g_privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;
    g_head = 0;
    g_count = 0;
    g_cap = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    g_privileged = (on != 0);
}

/* True if [addr, addr + len) lies entirely inside the registered region. */
static int user_range_ok(uintptr_t addr, size_t len)
{
    uintptr_t base = (uintptr_t)g_user_base;
    uintptr_t off;

    if (addr < base)
        return 0;
    off = addr - base;
    if (off > (uintptr_t)g_user_size)
        return 0;
    if ((uintptr_t)len > (uintptr_t)g_user_size - off)
        return 0;
    return 1;
}

/* The length field carries a 32-bit count: at least 1, upper half zero. */
static int length_field_ok(long raw)
{
    unsigned long v = (unsigned long)raw;

    if (v == 0)                  /* must be at least 1     */
        return 0;
    if ((v >> 32) != 0)          /* upper half is reserved */
        return 0;
    return 1;
}

static long do_push(long a0, long a1)
{
    uintptr_t addr = (uintptr_t)a0;
    size_t len, i;
    const unsigned char *src;

    if (!length_field_ok(a1))
        return -SYS_EINVAL;
    len = (size_t)(unsigned long)a1;
    if (!user_range_ok(addr, len))
        return -SYS_EFAULT;
    if (len > g_cap - g_count)   /* all or nothing, never a partial append */
        return -SYS_ENOSPC;

    src = g_user_base + (size_t)(addr - (uintptr_t)g_user_base);
    for (i = 0; i < len; i++)
        g_stage[(g_head + g_count + i) % g_cap] = src[i];
    g_count += len;
    return (long)g_count;
}

static long do_pop(long a0, long a1)
{
    uintptr_t addr = (uintptr_t)a0;
    size_t len, n, i;
    unsigned char *dst;

    if (!length_field_ok(a1))
        return -SYS_EINVAL;
    len = (size_t)(unsigned long)a1;
    n = (len < g_count) ? len : g_count;   /* remove up to `len` bytes */
    if (n == 0)
        return 0;
    if (!user_range_ok(addr, n))
        return -SYS_EFAULT;

    dst = g_user_base + (size_t)(addr - (uintptr_t)g_user_base);
    for (i = 0; i < n; i++)
        dst[i] = g_stage[(g_head + i) % g_cap];
    g_head = (g_head + n) % g_cap;
    g_count -= n;
    return (long)n;
}

static long do_limit(long a0)
{
    static unsigned char scratch[SYS_MAX_STAGING];
    size_t newcap, i;

    if (!g_privileged)           /* allowed only in the privileged state */
        return -SYS_EPERM;
    if (a0 < 1 || (unsigned long)a0 > (unsigned long)SYS_MAX_STAGING)
        return -SYS_EINVAL;
    newcap = (size_t)a0;
    if (newcap < g_count)        /* already-staged bytes would not fit */
        return -SYS_ENOSPC;

    /* Linearize the queue at offset 0, then apply the new capacity. */
    for (i = 0; i < g_count; i++)
        scratch[i] = g_stage[(g_head + i) % g_cap];
    for (i = 0; i < g_count; i++)
        g_stage[i] = scratch[i];
    g_head = 0;
    g_cap = newcap;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;                    /* no call takes a third argument */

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
