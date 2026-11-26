/*
 * syscall.c — simulated syscall layer over an explicit user address space.
 *
 * See syscall.h for the model and ABI.  All state lives in statics owned
 * by this module: no system allocator, no threads, no signals, no atomics.
 */

#include <stdint.h>

#include "syscall.h"

/* The registered user address space (set by sys_init). */
static unsigned char *user_base;
static size_t user_size;

/*
 * Kernel-side staging queue.  The backing store is one fixed table of
 * SYS_MAX_STAGING bytes; valid bytes always occupy stage[0 .. stage_count),
 * so the head of the FIFO is always stage[0] and the layout does not depend
 * on the currently configured capacity.  That lets SYS_LIMIT move the
 * capacity limit at any time without relocating queued data.
 */
static unsigned char stage[SYS_MAX_STAGING];
static size_t stage_count;              /* bytes currently queued        */
static size_t stage_cap;                /* configured capacity limit     */

/* Ambient simulated CPU privilege state (environment, not part of the ABI). */
static int privileged;

void sys_init(unsigned char *user_base_, size_t user_size_)
{
    user_base = user_base_;
    user_size = user_size_;
    stage_count = 0;
    stage_cap = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    privileged = (on != 0);
}

/*
 * Is the range [addr, addr+len) entirely inside the registered user region?
 * All arithmetic is done on unsigned integers so an overflowing end address
 * wraps instead of invoking undefined behaviour; a wrapped range simply
 * fails the containment test.
 */
static int range_ok(unsigned long addr, size_t len)
{
    unsigned long base = (unsigned long)(uintptr_t)user_base;
    unsigned long size = (unsigned long)user_size;

    if (addr < base)
        return 0;                       /* starts before the region      */
    if (addr - base > size)
        return 0;                       /* starts at or past the end     */
    return len <= size - (addr - base); /* fits in the remaining tail    */
}

/*
 * Extract and validate the length field carried in a 64-bit argument
 * register: the low half holds a 32-bit unsigned length that must be at
 * least 1; the upper half is reserved and must be zero.  Returns the length,
 * or 0 when the register violates either rule (the caller maps that to
 * -SYS_EINVAL).
 */
static size_t length_field(long reg)
{
    unsigned long u = (unsigned long)reg;

    if ((u >> 32) != 0)
        return 0;
    return (size_t)(unsigned int)u;     /* 0 also means "invalid"        */
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;                           /* no defined call uses a2       */

    switch (number) {
    case SYS_STAGE_SIZE:
        /* No arguments; report how many bytes are queued. */
        return (long)stage_count;

    case SYS_PUSH: {
        size_t len = length_field(a1);
        if (len == 0)
            return -SYS_EINVAL;
        if (!range_ok((unsigned long)a0, len))
            return -SYS_EFAULT;
        if (stage_count + len > stage_cap)
            return -SYS_ENOSPC;

        const unsigned char *src = (const unsigned char *)(uintptr_t)a0;
        for (size_t i = 0; i < len; i++)
            stage[stage_count + i] = src[i];
        stage_count += len;
        return (long)stage_count;       /* staged size after the call    */
    }

    case SYS_POP: {
        size_t len = length_field(a1);
        if (len == 0)
            return -SYS_EINVAL;

        /*
         * A short queue makes this a short read, not an error: at most
         * `len` bytes leave the queue.  Only the bytes actually written
         * have to lie inside the registered region.
         */
        size_t n = (len < stage_count) ? len : stage_count;
        if (n > 0 && !range_ok((unsigned long)a0, n))
            return -SYS_EFAULT;

        unsigned char *dst = (unsigned char *)(uintptr_t)a0;
        for (size_t i = 0; i < n; i++)
            dst[i] = stage[i];
        for (size_t i = n; i < stage_count; i++)
            stage[i - n] = stage[i];    /* keep the queue compacted      */
        stage_count -= n;
        return (long)n;                 /* bytes copied                  */
    }

    case SYS_LIMIT: {
        /*
         * Privilege gates the call itself; the new capacity is then an
         * ordinary argument.  Queued bytes are kept — only the limit
         * moves.
         */
        if (!privileged)
            return -SYS_EPERM;
        unsigned long cap = (unsigned long)a0;
        if (cap < 1 || cap > (unsigned long)SYS_MAX_STAGING)
            return -SYS_EINVAL;
        stage_cap = (size_t)cap;
        return 0;
    }

    default:
        return -SYS_EINVAL;
    }
}
