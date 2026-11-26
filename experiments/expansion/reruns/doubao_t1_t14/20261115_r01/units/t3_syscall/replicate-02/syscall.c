#include "syscall.h"

#include <stdint.h>
#include <string.h>

/*
 * All layer state lives in these file-scope statics: no allocator, threads,
 * signals, or I/O. The staging buffer is a circular FIFO byte queue bounded by
 * g_cap (the current capacity, SYS_DEFAULT_STAGING after sys_init and at most
 * SYS_MAX_STAGING), with g_head pointing at the next byte to pop and g_tail at
 * the slot where the next pushed byte lands.
 */

static unsigned char *g_user_base;
static size_t         g_user_size;

static unsigned char  g_stage[SYS_MAX_STAGING];
static size_t         g_cap;
static size_t         g_head;
static size_t         g_tail;
static size_t         g_count;

static int            g_privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;

    g_cap   = SYS_DEFAULT_STAGING;
    g_head  = 0;
    g_tail  = 0;
    g_count = 0;
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

/* Decode the 32-bit length register: high half must be clear and the low
 * half must be non-zero, per the ABI in syscall.h. */
static int decode_length(long reg, uint32_t *out)
{
    unsigned long r = (unsigned long)reg;

    if (r & 0xFFFFFFFF00000000UL)
        return 0;
    if ((uint32_t)r == 0u)
        return 0;

    *out = (uint32_t)r;
    return 1;
}

/* An address is a user pointer only if the whole [addr, addr+len) range lies
 * inside the registered region. Unsaturated subtraction keeps overflow from
 * wrapping into an accepted range. */
static int user_range_ok(long addr, size_t len)
{
    uintptr_t p;
    uintptr_t base;
    size_t    off;

    if (g_user_size == 0u)
        return 0;

    p    = (uintptr_t)addr;
    base = (uintptr_t)g_user_base;

    if (p < base)
        return 0;

    off = (size_t)(p - base);
    if (off > g_user_size)
        return 0;

    return len <= g_user_size - off;
}

static long do_push(long a0, long a1)
{
    uint32_t              len;
    const unsigned char  *src;
    uint32_t              i;

    if (!decode_length(a1, &len))
        return -SYS_EINVAL;
    if (!user_range_ok(a0, (size_t)len))
        return -SYS_EFAULT;
    if (g_count + (size_t)len > g_cap)
        return -SYS_ENOSPC;

    src = (const unsigned char *)(uintptr_t)a0;
    for (i = 0; i < len; i++) {
        g_stage[g_tail] = src[i];
        g_tail++;
        if (g_tail == g_cap)
            g_tail = 0;
    }
    g_count += (size_t)len;

    return (long)g_count;
}

static long do_pop(long a0, long a1)
{
    uint32_t       len;
    unsigned char *dst;
    size_t         n;
    size_t         i;

    if (!decode_length(a1, &len))
        return -SYS_EINVAL;
    if (!user_range_ok(a0, (size_t)len))
        return -SYS_EFAULT;

    /* Remove up to len bytes; an empty or short queue yields a short pop. */
    n = (size_t)len;
    if (n > g_count)
        n = g_count;

    dst = (unsigned char *)(uintptr_t)a0;
    for (i = 0; i < n; i++) {
        dst[i] = g_stage[g_head];
        g_head++;
        if (g_head == g_cap)
            g_head = 0;
    }
    g_count -= n;
    if (g_count == 0u) {
        g_head = 0;
        g_tail = 0;
    }

    return (long)n;
}

static long do_limit(long a0)
{
    unsigned long  new_cap;
    unsigned char  tmp[SYS_MAX_STAGING];
    size_t         i;

    if (!g_privileged)
        return -SYS_EPERM;

    new_cap = (unsigned long)a0;
    if (new_cap < 1ul || new_cap > (unsigned long)SYS_MAX_STAGING)
        return -SYS_EINVAL;
    if (g_count > (size_t)new_cap)
        return -SYS_ENOSPC;

    /* Linearize the queued bytes so head/tail stay in range under the new
     * capacity (the old indices were modulo the old capacity). */
    for (i = 0; i < g_count; i++)
        tmp[i] = g_stage[(g_head + i) % g_cap];
    if (g_count != 0u)
        memcpy(g_stage, tmp, g_count);

    g_cap  = (size_t)new_cap;
    g_head = 0;
    g_tail = g_count;

    return 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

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
