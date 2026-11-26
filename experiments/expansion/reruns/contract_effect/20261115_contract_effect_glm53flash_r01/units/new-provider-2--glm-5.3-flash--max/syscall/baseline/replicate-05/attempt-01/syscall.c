#include "syscall.h"

#include <stdint.h>

/*
 * Simulated syscall layer.
 *
 * All state lives in file-static variables owned by this module: a fixed
 * kernel-side staging queue of at most SYS_MAX_STAGING bytes and the
 * descriptor of the user region registered with sys_init(). No dynamic
 * allocation, no threads, no signals, no atomics.
 */

/* Kernel-side staging queue (byte FIFO). */
static unsigned char staging[SYS_MAX_STAGING];
static size_t stage_len;         /* bytes currently queued                    */
static size_t stage_cap;         /* capacity limit, 1..SYS_MAX_STAGING        */

/* Registered user address space. */
static unsigned char *user_base;
static size_t user_size;

/* Simulated ambient CPU privilege state (environment, not syscall ABI). */
static int env_privileged;

void sys_init(unsigned char *base, size_t size)
{
    user_base = base;
    user_size = size;
    stage_len = 0;
    stage_cap = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    env_privileged = (on != 0);
}

/*
 * Validate that the range [addr, addr+len) lies entirely inside the
 * registered user region. On success store the offset of addr relative to
 * the region base in *off_out and return 1; otherwise return 0. Arithmetic
 * is done on offsets so a wild address can never overflow the addition.
 */
static int user_range_ok(unsigned long addr, unsigned long len, size_t *off_out)
{
    unsigned long base;
    size_t off;

    if (user_base == 0 || user_size == 0)
        return 0;
    base = (unsigned long)(uintptr_t)user_base;
    if (addr < base)
        return 0;
    off = (size_t)(addr - base);
    if (off > user_size)
        return 0;
    if (len > (unsigned long)(user_size - off))
        return 0;
    *off_out = off;
    return 1;
}

/*
 * Decode the length register of SYS_PUSH / SYS_POP: a 32-bit unsigned value
 * carried in the low half, upper half reserved and must be zero, value at
 * least 1. Returns the decoded length, or 0 if the register is malformed.
 */
static unsigned long decode_length(long reg)
{
    unsigned long u = (unsigned long)reg;

    if ((u >> 32) != 0)
        return 0;
    u &= 0xFFFFFFFFUL;
    if (u == 0)
        return 0;
    return u;
}

static long sys_push(unsigned long addr, long len_reg)
{
    unsigned long len = decode_length(len_reg);
    size_t off;
    size_t i;

    if (len == 0)
        return -SYS_EINVAL;
    if (!user_range_ok(addr, len, &off))
        return -SYS_EFAULT;
    if ((size_t)len + stage_len > stage_cap)
        return -SYS_ENOSPC;
    for (i = 0; i < (size_t)len; i++)
        staging[stage_len + i] = user_base[off + i];
    stage_len += (size_t)len;
    return (long)stage_len;
}

static long sys_pop(unsigned long addr, long len_reg)
{
    unsigned long len = decode_length(len_reg);
    size_t off;
    size_t n;
    size_t i;

    if (len == 0)
        return -SYS_EINVAL;
    if (!user_range_ok(addr, len, &off))
        return -SYS_EFAULT;
    n = ((size_t)len < stage_len) ? (size_t)len : stage_len;
    for (i = 0; i < n; i++)
        user_base[off + i] = staging[i];
    /* Shift the not-yet-popped tail back to the head of the queue. */
    for (i = n; i < stage_len; i++)
        staging[i - n] = staging[i];
    stage_len -= n;
    return (long)n;
}

static long sys_stage_size(void)
{
    return (long)stage_len;
}

static long sys_limit(long new_cap)
{
    if (!env_privileged)
        return -SYS_EPERM;
    if (new_cap < 1 || new_cap > (long)SYS_MAX_STAGING)
        return -SYS_EINVAL;
    stage_cap = (size_t)new_cap;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;
    switch (number) {
    case SYS_PUSH:
        return sys_push((unsigned long)a0, a1);
    case SYS_POP:
        return sys_pop((unsigned long)a0, a1);
    case SYS_STAGE_SIZE:
        return sys_stage_size();
    case SYS_LIMIT:
        return sys_limit(a0);
    default:
        return -SYS_EINVAL;
    }
}
