#include <stdint.h>
#include <string.h>

#include "syscall.h"

/*
 * All kernel-side state lives in this translation unit's statics.  No system
 * allocator, no threads, no memory access outside the staging buffer and the
 * registered user region.
 */

static unsigned char g_staging[SYS_MAX_STAGING];
static size_t        g_staged;    /* bytes currently held in the staging queue */
static size_t        g_capacity;  /* current staging capacity (g_staged <= it) */

static unsigned char *g_user_base;
static size_t         g_user_size;

static int g_privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;
    g_staged    = 0;
    g_capacity  = SYS_DEFAULT_STAGING;
    /* The privilege bit is environment simulation; the contract leaves its
     * reset behavior unspecified, so it is deliberately left untouched. */
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

/* Validate the length register of SYS_PUSH/SYS_POP.  The length is a 32-bit
 * unsigned value in the low half; all upper bits must be zero and the value
 * must be at least 1.  Returns 0 and stores the length on success. */
static int decode_length(long a1, uint32_t *out_len)
{
    unsigned long field = (unsigned long)a1;

    /* any bit above the low 32 is set -> reserved bits must be zero */
    if (field & ~0xFFFFFFFFUL)
        return -SYS_EINVAL;

    uint32_t len = (uint32_t)field;
    if (len == 0)
        return -SYS_EINVAL;

    *out_len = len;
    return 0;
}

/* A raw user address is legal only when the whole [ptr, ptr+len) range lies
 * inside the registered region.  Uses only subtraction-based checks so that
 * address overflow can never wrap around into an apparently-valid range. */
static int user_range_ok(unsigned long ptr, size_t len)
{
    if (g_user_base == NULL || g_user_size == 0)
        return 0;
    if (len == 0)
        return 0;
    if (len > g_user_size)
        return 0;

    unsigned long base = (unsigned long)(uintptr_t)g_user_base;

    if (ptr < base)
        return 0;
    /* ptr >= base, so this subtraction cannot underflow; and
     * len <= g_user_size, so g_user_size - len cannot underflow. */
    if ((ptr - base) > (g_user_size - len))
        return 0;

    return 1;
}

static long do_push(long a0, long a1)
{
    uint32_t len;
    int err = decode_length(a1, &len);
    if (err != 0)
        return (long)err;

    unsigned long ptr = (unsigned long)(uintptr_t)a0;
    if (!user_range_ok(ptr, (size_t)len))
        return -SYS_EFAULT;

    /* Space check happens before any byte is touched: on failure neither the
     * staging contents nor the user memory may change. */
    if ((size_t)len > g_capacity - g_staged)
        return -SYS_ENOSPC;

    memcpy(g_staging + g_staged, (const void *)(uintptr_t)ptr, (size_t)len);
    g_staged += (size_t)len;

    return (long)g_staged;
}

static long do_pop(long a0, long a1)
{
    uint32_t len;
    int err = decode_length(a1, &len);
    if (err != 0)
        return (long)err;

    unsigned long ptr = (unsigned long)(uintptr_t)a0;
    if (!user_range_ok(ptr, (size_t)len))
        return -SYS_EFAULT;

    /* Empty queue: no-op success, mirroring read() returning 0. */
    if (g_staged == 0)
        return 0;

    size_t n = (size_t)len;
    if (n > g_staged)
        n = g_staged;

    /* FIFO: the oldest bytes leave the head of the queue. */
    memcpy((void *)(uintptr_t)ptr, g_staging, n);
    g_staged -= n;
    if (g_staged != 0)
        memmove(g_staging, g_staging + n, g_staged);

    return (long)n;
}

static long do_limit(long a0)
{
    if (!g_privileged)
        return -SYS_EPERM;

    long new_capacity = a0;
    if (new_capacity < 1 ||
        new_capacity > (long)SYS_MAX_STAGING ||
        (size_t)new_capacity < g_staged)
        return -SYS_EINVAL;

    g_capacity = (size_t)new_capacity;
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
        /* a0..a2 are ignored; with no registered region the staged count
         * is zero anyway because sys_init() reset it. */
        return (long)g_staged;
    case SYS_LIMIT:
        return do_limit(a0);
    default:
        return -SYS_EINVAL;
    }
}
