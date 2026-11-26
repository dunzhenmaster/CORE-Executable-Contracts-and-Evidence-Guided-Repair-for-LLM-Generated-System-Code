#include "syscall.h"

#include <stdint.h>
#include <string.h>

/*
 * Simulated syscall layer implementation.
 *
 * All kernel-side state lives in file-scope statics: a fixed-size circular
 * staging queue plus the registered user region descriptor and the simulated
 * privilege flag. No allocation, threads, signals, atomics or file I/O.
 */

/* Staging queue storage and bookkeeping. */
static unsigned char g_stage[SYS_MAX_STAGING];
static size_t g_cap = SYS_DEFAULT_STAGING; /* current capacity           */
static size_t g_head;                      /* index of next byte to pop */
static size_t g_count;                     /* number of staged bytes    */

/* Registered user region. */
static unsigned char *g_base;
static size_t g_size;

/* Simulated ambient CPU privilege state. */
static int g_privileged;

/* Scratch space used only when compacting the queue on SYS_LIMIT. */
static unsigned char g_compact[SYS_MAX_STAGING];

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_base = user_base;
    g_size = user_size;

    g_cap = SYS_DEFAULT_STAGING;
    g_head = 0;
    g_count = 0;

    g_privileged = 0;
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

/*
 * Validate the length register of SYS_PUSH/SYS_POP. The value is a 32-bit
 * unsigned length in the low half (must be at least 1); the upper half is
 * reserved and must be zero.
 */
static int length_valid(long a1, size_t *out_len)
{
    unsigned long reg = (unsigned long)a1;

    if ((reg >> 32) != 0)
        return 0;

    uint32_t low = (uint32_t)(reg & 0xffffffffUL);
    if (low == 0U)
        return 0;

    *out_len = (size_t)low;
    return 1;
}

/*
 * A user pointer is usable only when the whole [ptr, ptr + len) range lies
 * inside the registered region.
 */
static int user_range_ok(long a0, size_t len)
{
    uintptr_t lo;
    uintptr_t hi;
    uintptr_t p;

    if (g_base == NULL || g_size == 0U)
        return 0;

    lo = (uintptr_t)g_base;
    hi = lo + g_size;
    p = (uintptr_t)a0;

    if (p < lo || p > hi)
        return 0;

    /* p <= hi here, so hi - p cannot underflow. */
    return len <= (size_t)(hi - p);
}

/* Append n bytes (known to fit) from user memory into the queue tail. */
static void stage_push(const unsigned char *src, size_t n)
{
    size_t tail = (g_head + g_count) % g_cap;
    size_t first = g_cap - tail;

    if (first > n)
        first = n;

    memcpy(g_stage + tail, src, first);
    if (n > first)
        memcpy(g_stage, src + first, n - first);

    g_count += n;
}

/* Remove n bytes (n <= g_count) from the queue head into user memory. */
static void stage_pop(unsigned char *dst, size_t n)
{
    size_t first = g_cap - g_head;

    if (first > n)
        first = n;

    memcpy(dst, g_stage + g_head, first);
    if (n > first)
        memcpy(dst + first, g_stage, n - first);

    g_head = (g_head + n) % g_cap;
    g_count -= n;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        size_t len;

        if (!length_valid(a1, &len))
            return -SYS_EINVAL;
        if (!user_range_ok(a0, len))
            return -SYS_EFAULT;
        if (len > g_cap - g_count)
            return -SYS_ENOSPC;

        stage_push((const unsigned char *)(uintptr_t)a0, len);
        return (long)g_count;
    }

    case SYS_POP: {
        size_t len;
        size_t n;

        if (!length_valid(a1, &len))
            return -SYS_EINVAL;
        if (!user_range_ok(a0, len))
            return -SYS_EFAULT;

        /* Up to `len` bytes: whatever the queue currently holds. */
        n = (len > g_count) ? g_count : len;
        if (n > 0U)
            stage_pop((unsigned char *)(uintptr_t)a0, n);

        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)g_count;

    case SYS_LIMIT: {
        size_t new_cap;
        size_t i;

        if (!g_privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > (long)SYS_MAX_STAGING)
            return -SYS_EINVAL;

        new_cap = (size_t)a0;
        if (g_count > new_cap)
            return -SYS_ENOSPC;

        /*
         * Compact the live bytes to the front so the head index stays valid
         * under the (possibly smaller) new capacity.
         */
        for (i = 0; i < g_count; i++)
            g_compact[i] = g_stage[(g_head + i) % g_cap];
        if (g_count > 0U)
            memcpy(g_stage, g_compact, g_count);

        g_head = 0;
        g_cap = new_cap;
        return 0;
    }

    default:
        return -SYS_EINVAL;
    }
}
