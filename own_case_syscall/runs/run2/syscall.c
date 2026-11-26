/*
 * Simulated syscall layer (see syscall.h for the model and the ABI).
 *
 * State layout
 * ------------
 *   stage[]         : the kernel-side staging buffer, one physical byte array of
 *                     SYS_MAX_STAGING bytes. It holds a FIFO queue whose first
 *                     element is stage[0] and whose last element is
 *                     stage[stage_count - 1]; PUSH appends at the tail and POP
 *                     takes bytes from the head (see pop(), which shifts the
 *                     remaining bytes down).
 *   stage_count     : number of bytes currently staged (queue length).
 *   stage_capacity  : current soft capacity, always <= SYS_MAX_STAGING and
 *                     always >= stage_count. sys_init() resets it to
 *                     SYS_DEFAULT_STAGING.
 *   user_base/size  : the registered user region; a raw address is a user
 *                     pointer only if the whole range it designates lies inside
 *                     [user_base, user_base + user_size].
 *   privileged      : the simulated ambient privilege state (off initially).
 *
 * All of the above live in statics owned by this layer: no allocator, no
 * threads, and the only memory ever touched is stage[] and the validated part
 * of the registered user region.
 */

#include "syscall.h"

#include <stdint.h>

static unsigned char stage[SYS_MAX_STAGING];
static size_t stage_count = 0;
static size_t stage_capacity = SYS_DEFAULT_STAGING;

static unsigned char *user_base = 0;
static size_t user_size = 0;

static int privileged = 0;

void sys_init(unsigned char *base, size_t size)
{
    /* Register the user region (a null region designates nothing). */
    user_base = base;
    user_size = (base != 0) ? size : 0;

    /* Reset the staging state: empty queue, default capacity. */
    stage_count = 0;
    stage_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    privileged = (on != 0);
}

/*
 * Does the range [ptr, ptr + len) lie entirely inside the registered user
 * region? Performs the comparison in unsigned arithmetic and without any
 * addition that could wrap, so no address/length pair can slip through.
 */
static int user_range_ok(uint64_t ptr, uint64_t len)
{
    uint64_t base, end;

    if (user_base == 0)
        return 0;

    base = (uint64_t)(uintptr_t)user_base;
    end = base + (uint64_t)user_size;
    if (end < base)              /* defensive: overflow of base + size */
        end = base;

    if (ptr < base || ptr > end)
        return 0;
    if (len > end - ptr)         /* cannot wrap: len and end - ptr are unsigned */
        return 0;
    return 1;
}

/*
 * Decode a length field: a 32-bit unsigned value carried in the low half of the
 * register, with the reserved upper half required to be zero.
 */
static int decode_length(long reg, uint32_t *out)
{
    uint64_t v = (uint64_t)reg;

    if ((v >> 32) != 0)
        return 0;
    *out = (uint32_t)v;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        uint64_t ptr = (uint64_t)a0;
        uint32_t len;
        const unsigned char *src;
        uint32_t i;

        if (!decode_length(a1, &len))
            return -SYS_EINVAL;
        if (!user_range_ok(ptr, (uint64_t)len))
            return -SYS_EFAULT;

        /* Atomic: reject the whole append if it does not fit. */
        if ((size_t)len > stage_capacity - stage_count)
            return -SYS_ENOSPC;

        src = (const unsigned char *)(uintptr_t)ptr;
        for (i = 0; i < len; i++)
            stage[stage_count + i] = src[i];
        stage_count += (size_t)len;

        return (long)stage_count;
    }

    case SYS_POP: {
        uint64_t ptr = (uint64_t)a0;
        uint32_t len;
        size_t n, i;
        unsigned char *dst;

        if (!decode_length(a1, &len))
            return -SYS_EINVAL;

        /* "up to length bytes": the amount actually copied is what the user
         * buffer must be able to hold. */
        n = stage_count;
        if ((uint64_t)len < (uint64_t)n)
            n = (size_t)len;

        if (!user_range_ok(ptr, (uint64_t)n))
            return -SYS_EFAULT;

        dst = (unsigned char *)(uintptr_t)ptr;
        for (i = 0; i < n; i++)
            dst[i] = stage[i];

        if (n > 0) {
            stage_count -= n;
            for (i = 0; i < stage_count; i++)
                stage[i] = stage[i + n];
        }

        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)stage_count;

    case SYS_LIMIT: {
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 0)
            return -SYS_EINVAL;
        if ((uint64_t)a0 > (uint64_t)SYS_MAX_STAGING)
            return -SYS_EINVAL;
        /* The buffer cannot be shrunk below the bytes it already holds. */
        if ((size_t)a0 < stage_count)
            return -SYS_EINVAL;

        stage_capacity = (size_t)a0;
        return 0;
    }

    default:
        return -SYS_EINVAL;
    }
}
