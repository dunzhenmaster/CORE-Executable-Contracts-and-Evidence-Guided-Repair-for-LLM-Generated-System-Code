#include "syscall.h"

#include <stdint.h>
#include <string.h>

static unsigned char staging[SYS_MAX_STAGING];
static size_t stage_head;   /* index of the first staged byte */
static size_t stage_count;  /* number of staged bytes */
static size_t stage_cap;    /* current staging capacity */

static unsigned char *user_base;
static size_t user_size;
static int privileged;

void sys_init(unsigned char *base, size_t size)
{
    user_base = base;
    user_size = size;
    stage_head = 0;
    stage_count = 0;
    stage_cap = SYS_DEFAULT_STAGING;
    privileged = 0;
}

void sys_env_set_privileged(int on)
{
    privileged = on ? 1 : 0;
}

/* The length register holds a 32-bit value in its low half; the upper half is
 * reserved and the value must be at least 1. */
static int decode_len(long field, size_t *out)
{
    uint64_t v = (uint64_t)field;

    if ((v >> 32) != 0)
        return 0;
    if ((uint32_t)v == 0)
        return 0;

    *out = (size_t)(uint32_t)v;
    return 1;
}

/* A user pointer designates a range of len bytes; the whole range must lie
 * inside the registered region. */
static int user_range_ok(uintptr_t ptr, size_t len)
{
    uintptr_t base = (uintptr_t)user_base;
    uintptr_t off;

    if (ptr < base)
        return 0;

    off = ptr - base;
    if (off > user_size)
        return 0;
    if (len > user_size - (size_t)off)
        return 0;

    return 1;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        size_t len;
        uintptr_t ptr = (uintptr_t)a0;

        if (!decode_len(a1, &len))
            return -SYS_EINVAL;
        if (!user_range_ok(ptr, len))
            return -SYS_EFAULT;
        if (stage_count + len > stage_cap)
            return -SYS_ENOSPC;

        if (stage_head + stage_count + len > sizeof staging) {
            memmove(staging, staging + stage_head, stage_count);
            stage_head = 0;
        }

        memcpy(staging + stage_head + stage_count, (const void *)ptr, len);
        stage_count += len;

        return (long)stage_count;
    }
    case SYS_POP: {
        size_t len;
        size_t n;
        uintptr_t ptr = (uintptr_t)a0;

        if (!decode_len(a1, &len))
            return -SYS_EINVAL;
        if (!user_range_ok(ptr, len))
            return -SYS_EFAULT;

        n = (stage_count < len) ? stage_count : len;
        if (n != 0)
            memcpy((void *)ptr, staging + stage_head, n);

        stage_head += n;
        stage_count -= n;
        if (stage_count == 0)
            stage_head = 0;

        return (long)n;
    }
    case SYS_STAGE_SIZE:
        return (long)stage_count;
    case SYS_LIMIT: {
        long cap = a0;

        if (!privileged)
            return -SYS_EPERM;
        if (cap < 1 || cap > SYS_MAX_STAGING)
            return -SYS_EINVAL;

        stage_cap = (size_t)cap;
        return 0;
    }
    default:
        return -SYS_EINVAL;
    }
}
