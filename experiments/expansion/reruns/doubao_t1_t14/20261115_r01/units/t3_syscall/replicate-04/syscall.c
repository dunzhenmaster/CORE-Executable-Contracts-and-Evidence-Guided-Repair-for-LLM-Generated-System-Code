#include "syscall.h"

#include <stdint.h>
#include <string.h>

/*
 * Simulated syscall layer implementation.
 *
 * All state is file-scope static. The staging buffer is a FIFO byte queue
 * stored linearly in g_stage[g_head .. g_head + g_count); when the tail of
 * the occupied range reaches the capacity the queue is compacted back to
 * offset 0. The queue never holds more than g_capacity bytes, and
 * g_capacity never exceeds SYS_MAX_STAGING, so the fixed buffer always fits.
 */

static unsigned char g_stage[SYS_MAX_STAGING];
static size_t g_head;       /* index of the first staged byte            */
static size_t g_count;      /* number of bytes currently staged          */
static size_t g_capacity;   /* current staging limit (<= SYS_MAX_STAGING)*/

static unsigned char *g_user_base;
static size_t g_user_size;

static int g_privileged;    /* simulated ambient privilege state         */

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;

    g_head = 0;
    g_count = 0;
    g_capacity = SYS_DEFAULT_STAGING;

    g_privileged = 0;
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

/*
 * Decode the length register of SYS_PUSH/SYS_POP. The low 32 bits carry a
 * length that must be at least 1; the upper 32 bits must be zero.
 * Returns 0 and fills *len on success, otherwise -SYS_EINVAL.
 */
static int decode_length(long a1, uint32_t *len)
{
    uint64_t reg = (uint64_t)a1;

    if ((reg >> 32) != 0u)
        return -SYS_EINVAL;

    uint32_t low = (uint32_t)(reg & 0xffffffffu);
    if (low < 1u)
        return -SYS_EINVAL;

    *len = low;
    return 0;
}

/*
 * A user address is usable only when the whole [a0, a0 + len) range lies
 * inside the registered region. The subtraction-style bounds check cannot
 * overflow regardless of where a0 points.
 */
static int user_range_ok(long a0, uint32_t len)
{
    uintptr_t p = (uintptr_t)a0;
    uintptr_t base = (uintptr_t)g_user_base;
    size_t n = (size_t)len;

    if (p < base)
        return 0;
    if (n > g_user_size)
        return 0;

    size_t off = (size_t)(p - base);
    if (off > g_user_size - n)
        return 0;

    return 1;
}

static long do_push(long a0, long a1)
{
    uint32_t len;
    int err = decode_length(a1, &len);
    if (err != 0)
        return err;

    if (!user_range_ok(a0, len))
        return -SYS_EFAULT;

    /* Reject up front so a failed call never mutates the queue. */
    if ((size_t)len > g_capacity - g_count)
        return -SYS_ENOSPC;

    /* Compact toward offset 0 if the tail of the queue lacks room. */
    if (g_head + g_count + (size_t)len > g_capacity) {
        memmove(g_stage, g_stage + g_head, g_count);
        g_head = 0;
    }

    memcpy(g_stage + g_head + g_count,
           (const void *)(uintptr_t)a0, (size_t)len);
    g_count += (size_t)len;

    return (long)g_count;
}

static long do_pop(long a0, long a1)
{
    uint32_t len;
    int err = decode_length(a1, &len);
    if (err != 0)
        return err;

    if (!user_range_ok(a0, len))
        return -SYS_EFAULT;

    /* Up to `len` bytes: a drain larger than the queue is not an error. */
    size_t n = g_count < (size_t)len ? g_count : (size_t)len;
    if (n != 0u) {
        memcpy((void *)(uintptr_t)a0, g_stage + g_head, n);
        g_head += n;
        g_count -= n;
        if (g_count == 0u)
            g_head = 0;
    }

    return (long)n;
}

static long do_limit(long a0)
{
    if (!g_privileged)
        return -SYS_EPERM;

    if (a0 < 1 || a0 > (long)SYS_MAX_STAGING)
        return -SYS_EINVAL;

    size_t new_capacity = (size_t)a0;

    /* The new limit must still hold every byte already staged. */
    if (new_capacity < g_count)
        return -SYS_ENOSPC;

    /* Normalize to offset 0 so indices stay within the new capacity. */
    if (g_head != 0u && g_count != 0u) {
        memmove(g_stage, g_stage + g_head, g_count);
        g_head = 0;
    }

    g_capacity = new_capacity;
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
