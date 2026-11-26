#include "syscall.h"

#include <stdint.h>

/*
 * Simulated syscall layer. All state lives in file-scope statics: no
 * allocator, no threads, no I/O. The staging area is a fixed byte queue
 * held in a static array; a circular head/count pair indexes it.
 */

static unsigned char *g_user_base;
static size_t         g_user_size;

static unsigned char  g_stage[SYS_MAX_STAGING];
static size_t         g_capacity;   /* current staging limit              */
static size_t         g_head;       /* index of the oldest staged byte    */
static size_t         g_count;      /* number of bytes currently staged   */

static int            g_privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;

    g_capacity = SYS_DEFAULT_STAGING;
    g_head = 0;
    g_count = 0;
    g_privileged = 0;
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

/* An address is a user pointer only if the whole [addr, addr+len) range
 * lies inside the registered region. Arithmetic is arranged so no
 * unsigned wrap can hide an out-of-range address. */
static int user_range_ok(uintptr_t addr, size_t len)
{
    uintptr_t base;
    uintptr_t offset;

    if (g_user_base == 0 || g_user_size == 0 || len == 0)
        return 0;

    base = (uintptr_t)g_user_base;
    if (addr < base)
        return 0;

    if (len > g_user_size)
        return 0;

    offset = addr - base;
    return offset <= g_user_size - len;
}

/* Validate the 32-bit length register: low half non-zero, high half zero. */
static int parse_length(long reg, uint32_t *out)
{
    unsigned long raw = (unsigned long)reg;
    uint32_t len;

    if ((raw >> 32) != 0)
        return -SYS_EINVAL;

    len = (uint32_t)raw;
    if (len == 0)
        return -SYS_EINVAL;

    *out = len;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_STAGE_SIZE:
        return (long)g_count;

    case SYS_PUSH: {
        uint32_t len;
        int err = parse_length(a1, &len);
        uintptr_t addr;
        uint32_t i;

        if (err != 0)
            return err;

        addr = (uintptr_t)a0;
        if (!user_range_ok(addr, (size_t)len))
            return -SYS_EFAULT;

        /* All-or-nothing: refuse the call before touching the queue. */
        if (g_count + (size_t)len > g_capacity)
            return -SYS_ENOSPC;

        for (i = 0; i < len; i++) {
            size_t slot = (g_head + g_count + i) % SYS_MAX_STAGING;
            g_stage[slot] = ((const unsigned char *)addr)[i];
        }
        g_count += len;
        return (long)g_count;
    }

    case SYS_POP: {
        uint32_t len;
        int err = parse_length(a1, &len);
        uintptr_t addr;
        size_t n;
        size_t i;

        if (err != 0)
            return err;

        addr = (uintptr_t)a0;
        if (!user_range_ok(addr, (size_t)len))
            return -SYS_EFAULT;

        n = g_count < (size_t)len ? g_count : (size_t)len;
        for (i = 0; i < n; i++) {
            size_t slot = (g_head + i) % SYS_MAX_STAGING;
            ((unsigned char *)addr)[i] = g_stage[slot];
        }

        g_head = (g_head + n) % SYS_MAX_STAGING;
        g_count -= n;
        return (long)n;
    }

    case SYS_LIMIT: {
        long new_cap = a0;

        if (!g_privileged)
            return -SYS_EPERM;
        if (new_cap < 1 || new_cap > SYS_MAX_STAGING)
            return -SYS_EINVAL;

        g_capacity = (size_t)new_cap;
        return 0;
    }

    default:
        return -SYS_EINVAL;
    }
}
