#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* All layer state is owned by this module. */
static unsigned char stage_buf[SYS_MAX_STAGING];
static size_t stage_head;
static size_t stage_len;
static size_t stage_cap;
static unsigned char *user_base;
static size_t user_size;
static int privileged;

/* Check that [addr, addr + len) lies entirely inside the registered user
 * region.  Overflow-safe. */
static int user_range_ok(long addr, size_t len)
{
    uintptr_t start;
    uintptr_t base;
    size_t off;

    if (user_size == 0 || user_base == 0)
        return 0;

    start = (uintptr_t)addr;
    base = (uintptr_t)user_base;

    if (start < base)
        return 0;
    off = (size_t)(start - base);
    if (off > user_size)
        return 0;
    if (len > user_size - off)
        return 0;
    return 1;
}

/* Validate the length register: low 32 bits unsigned, >= 1, upper half zero. */
static int length_ok(long reg, size_t *out)
{
    uint64_t v = (uint64_t)reg;

    if ((v >> 32) != 0)
        return 0;
    if ((uint32_t)v == 0)
        return 0;
    *out = (size_t)(uint32_t)v;
    return 1;
}

void sys_init(unsigned char *ub, size_t us)
{
    user_base = ub;
    user_size = us;
    stage_head = 0;
    stage_len = 0;
    stage_cap = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    privileged = on ? 1 : 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    size_t len;
    size_t n;

    (void)a2;

    switch (number) {
    case SYS_PUSH:
        if (!length_ok(a1, &len))
            return -SYS_EINVAL;
        if (!user_range_ok(a0, len))
            return -SYS_EFAULT;
        if (len > stage_cap - stage_len)
            return -SYS_ENOSPC;
        if (stage_head + stage_len + len > stage_cap) {
            /* Compact the queue back to the start of the buffer. */
            if (stage_len != 0)
                memmove(stage_buf, stage_buf + stage_head, stage_len);
            stage_head = 0;
        }
        memcpy(stage_buf + stage_head + stage_len,
               (const void *)(uintptr_t)a0, len);
        stage_len += len;
        return (long)stage_len;

    case SYS_POP:
        if (!length_ok(a1, &len))
            return -SYS_EINVAL;
        if (!user_range_ok(a0, len))
            return -SYS_EFAULT;
        n = stage_len < len ? stage_len : len;
        if (n == 0)
            return 0;
        memcpy((void *)(uintptr_t)a0, stage_buf + stage_head, n);
        stage_head += n;
        stage_len -= n;
        if (stage_len == 0)
            stage_head = 0;
        return (long)n;

    case SYS_STAGE_SIZE:
        return (long)stage_len;

    case SYS_LIMIT:
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        if ((size_t)a0 < stage_len)
            return -SYS_EINVAL;
        stage_cap = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
