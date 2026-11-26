#include <stdint.h>
#include <string.h>

#include "syscall.h"

/*
 * All layer state is file-scope static.  The staging area is a ring buffer
 * sized for the largest capacity SYS_LIMIT can select; g_cap is the capacity
 * currently in effect (the ring never indexes past it).
 */
static unsigned char g_stage[SYS_MAX_STAGING];
static unsigned char *g_user_base;
static size_t         g_user_size;
static size_t         g_cap;        /* active staging capacity              */
static size_t         g_head;       /* ring index of the next byte to pop   */
static size_t         g_count;      /* number of bytes currently staged     */
static int            g_privileged; /* simulated ambient privilege state    */

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;
    g_cap = SYS_DEFAULT_STAGING;
    g_head = 0;
    g_count = 0;
    g_privileged = 0;
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

/* A user pointer is valid only when the entire [ptr, ptr+len) range lies
 * inside the region registered with sys_init(). */
static int user_range_ok(uintptr_t ptr, size_t len)
{
    if (g_user_base == 0)
        return 0;

    uintptr_t base = (uintptr_t)g_user_base;
    uintptr_t end  = base + g_user_size;

    if (ptr < base || ptr > end)
        return 0;

    return len <= (size_t)(end - ptr);
}

/* The length register holds a 32-bit unsigned value in its low half:
 * the upper half must be clear and the value must be at least 1. */
static long parse_length(long a1, size_t *out)
{
    if (((unsigned long)a1 & 0xFFFFFFFF00000000UL) != 0)
        return -SYS_EINVAL;

    uint32_t len = (uint32_t)a1;
    if (len == 0)
        return -SYS_EINVAL;

    *out = (size_t)len;
    return 0;
}

static long do_push(uintptr_t src, size_t len)
{
    if (!user_range_ok(src, len))
        return -SYS_EFAULT;

    /* Guarded against g_count exceeding g_cap after a SYS_LIMIT shrink. */
    size_t available = (g_count >= g_cap) ? 0 : g_cap - g_count;
    if (len > available)
        return -SYS_ENOSPC;

    size_t tail  = (g_head + g_count) % g_cap;
    size_t chunk = g_cap - tail;          /* room from tail to ring wrap   */
    if (chunk > len)
        chunk = len;

    memcpy(g_stage + tail, (const void *)src, chunk);
    if (len > chunk)
        memcpy(g_stage, (const void *)(src + chunk), len - chunk);

    g_count += len;
    return (long)g_count;
}

static long do_pop(uintptr_t dst, size_t len)
{
    if (!user_range_ok(dst, len))
        return -SYS_EFAULT;

    /* Up to len bytes: an empty (or partly filled) queue simply yields fewer. */
    size_t n = (len < g_count) ? len : g_count;
    if (n != 0) {
        size_t chunk = g_cap - g_head;    /* bytes from head to ring wrap   */
        if (chunk > n)
            chunk = n;

        memcpy((void *)dst, g_stage + g_head, chunk);
        if (n > chunk)
            memcpy((void *)(dst + chunk), g_stage, n - chunk);

        g_head = (g_head + n) % g_cap;
        g_count -= n;
    }

    return (long)n;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_STAGE_SIZE:
        return (long)g_count;

    case SYS_PUSH:
    case SYS_POP: {
        size_t len;
        long err = parse_length(a1, &len);
        if (err != 0)
            return err;

        uintptr_t ptr = (uintptr_t)a0;
        if (number == SYS_PUSH)
            return do_push(ptr, len);
        return do_pop(ptr, len);
    }

    case SYS_LIMIT:
        if (!g_privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        g_cap = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
