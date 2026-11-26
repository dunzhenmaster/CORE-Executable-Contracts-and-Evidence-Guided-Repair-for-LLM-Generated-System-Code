#include "syscall.h"

#include <stdint.h>
#include <string.h>

/*
 * Simulated syscall layer. All kernel-side state lives in these statics;
 * no allocation, threads, signals, atomics or filesystem access are used.
 */

/* The staging byte queue. Bytes occupy g_stage[0 .. g_stage_size). */
static unsigned char g_stage[SYS_MAX_STAGING];
static size_t g_stage_size;
static size_t g_capacity = SYS_DEFAULT_STAGING;

/* The registered user region. */
static unsigned char *g_user_base;
static size_t g_user_size;

/* Emulated ambient privilege state (environment, not ABI state). */
static int g_privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;
    g_stage_size = 0;
    g_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

/*
 * Validate the length register of SYS_PUSH/SYS_POP: the upper 32 bits must
 * be zero and the low 32 bits (an unsigned length) must be at least 1.
 * Returns 0 on success, -SYS_EINVAL otherwise.
 */
static long check_length(long a1, size_t *out_length)
{
    unsigned long raw = (unsigned long)a1;

    if ((raw >> 32) != 0UL)
        return -(long)SYS_EINVAL;

    unsigned long low = raw & 0xFFFFFFFFUL;
    if (low == 0UL)
        return -(long)SYS_EINVAL;

    *out_length = (size_t)low;
    return 0;
}

/*
 * A user pointer is usable only if the whole [ptr, ptr + length) range lies
 * inside the registered user region.
 */
static int user_range_ok(uintptr_t ptr, size_t length)
{
    if (g_user_base == NULL || g_user_size == 0)
        return 0;

    uintptr_t base = (uintptr_t)g_user_base;
    uintptr_t end = base + g_user_size;

    if (ptr < base || ptr > end)
        return 0;

    /* ptr <= end here, so end - ptr cannot underflow. */
    if (length > (size_t)(end - ptr))
        return 0;

    return 1;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_STAGE_SIZE:
        return (long)g_stage_size;

    case SYS_PUSH: {
        size_t length;
        long err = check_length(a1, &length);
        if (err < 0)
            return err;

        uintptr_t ptr = (uintptr_t)a0;
        if (!user_range_ok(ptr, length))
            return -(long)SYS_EFAULT;

        if (length > g_capacity - g_stage_size)
            return -(long)SYS_ENOSPC;

        memcpy(g_stage + g_stage_size, (const void *)ptr, length);
        g_stage_size += length;
        return (long)g_stage_size;
    }

    case SYS_POP: {
        size_t length;
        long err = check_length(a1, &length);
        if (err < 0)
            return err;

        uintptr_t ptr = (uintptr_t)a0;
        if (!user_range_ok(ptr, length))
            return -(long)SYS_EFAULT;

        size_t n = (length > g_stage_size) ? g_stage_size : length;
        if (n != 0) {
            memcpy((void *)ptr, g_stage, n);
            g_stage_size -= n;
            /* Keep the queue compact so the head stays at index 0. */
            memmove(g_stage, g_stage + n, g_stage_size);
        }
        return (long)n;
    }

    case SYS_LIMIT: {
        if (!g_privileged)
            return -(long)SYS_EPERM;

        long new_capacity = a0;
        if (new_capacity < 1 || new_capacity > SYS_MAX_STAGING)
            return -(long)SYS_EINVAL;

        /* Never shrink below the bytes currently held in the queue. */
        if ((size_t)new_capacity < g_stage_size)
            return -(long)SYS_EINVAL;

        g_capacity = (size_t)new_capacity;
        return 0;
    }

    default:
        return -(long)SYS_EINVAL;
    }
}
