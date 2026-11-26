#include "syscall.h"

/*
 * Simulated syscall layer (contract.md is the authoritative spec).
 *
 * All kernel-side state lives in statics owned by this module: one staging
 * buffer used as a compacted FIFO byte queue, the registered user region and
 * the simulated privilege bit. No system allocator, no threads, no signals,
 * no atomics; nothing outside the staging buffer and the registered user
 * region is ever read or written.
 */

static unsigned char staging[SYS_MAX_STAGING];
static size_t staged_bytes = 0;
static size_t capacity = SYS_DEFAULT_STAGING;
static unsigned char *reg_base = 0;
static size_t reg_size = 0;
static int privileged = 0;

void sys_init(unsigned char *user_base, size_t user_size)
{
    reg_base = user_base;
    reg_size = user_size;
    staged_bytes = 0;
    capacity = SYS_DEFAULT_STAGING;
    /* Resetting the environment privilege bit here is left unspecified by
     * the contract; the suite always sets it explicitly. */
    privileged = 0;
}

void sys_env_set_privileged(int on)
{
    privileged = (on != 0);
}

/* Rule 3/8: the whole [addr, addr+len) must lie inside the registered user
 * region, otherwise the pointer is not a usable user pointer. Callers pass
 * len >= 1. Arithmetic on unsigned longs so a wrapping a0+len can never
 * produce a false "inside". */
static int range_ok(unsigned long addr, unsigned long len)
{
    unsigned long base;
    unsigned long off;

    if (reg_base == 0 || reg_size == 0)
        return 0;                       /* no registered region: EFAULT */
    base = (unsigned long)reg_base;
    if (addr < base)
        return 0;                       /* before the region (incl. NULL) */
    off = addr - base;
    if (off >= reg_size)
        return 0;                       /* starts at or past the end */
    if (len > reg_size - off)
        return 0;                       /* crosses the region end or wraps */
    return 1;
}

/* Rules 3-6: validate, then append; never a partial copy, never writes to
 * user memory. */
static long do_push(unsigned long addr, unsigned long len)
{
    unsigned char *src;
    size_t i;

    if (!range_ok(addr, len))
        return -SYS_EFAULT;
    if (len > (unsigned long)(capacity - staged_bytes))
        return -SYS_ENOSPC;             /* staging left untouched */
    src = (unsigned char *)addr;
    for (i = 0; i < len; i++)
        staging[staged_bytes + i] = src[i];
    staged_bytes += (size_t)len;
    return (long)staged_bytes;
}

/* Rules 7-12: validate the full requested range (write direction), then pop
 * min(len, staged) bytes from the head; an empty queue is a no-op success
 * returning 0. Only [a0, a0+n) is written. */
static long do_pop(unsigned long addr, unsigned long len)
{
    unsigned char *dst;
    size_t n;
    size_t i;

    if (!range_ok(addr, len))
        return -SYS_EFAULT;
    if (staged_bytes == 0)
        return 0;
    n = (size_t)len;
    if (n > staged_bytes)
        n = staged_bytes;
    dst = (unsigned char *)addr;
    for (i = 0; i < n; i++)
        dst[i] = staging[i];
    for (i = n; i < staged_bytes; i++)  /* move the remainder to the head */
        staging[i - n] = staging[i];
    staged_bytes -= n;
    return (long)n;
}

long sys_call(long number, long a0, long a1, long a2)
{
    unsigned long len_field;

    (void)a2;                           /* no call takes a third argument */

    switch (number) {
    case SYS_PUSH:
    case SYS_POP:
        /* Rules 1/7: the length register carries a 32-bit unsigned value in
         * its low half; the upper half is reserved and must be zero, and the
         * length must be at least 1. No silent truncation. */
        if ((unsigned long)a1 >> 32 != 0)
            return -SYS_EINVAL;
        len_field = (unsigned long)a1 & 0xFFFFFFFFUL;
        if (len_field == 0)
            return -SYS_EINVAL;
        if (number == SYS_PUSH)
            return do_push((unsigned long)a0, len_field);
        return do_pop((unsigned long)a0, len_field);

    case SYS_STAGE_SIZE:
        /* Rule 13: a0..a2 ignored. Does not read the privilege bit (rule 20). */
        return (long)staged_bytes;

    case SYS_LIMIT:
        /* Rule 14: privilege first, state untouched on refusal. */
        if (!privileged)
            return -SYS_EPERM;
        /* Rule 15: 1 <= new <= SYS_MAX_STAGING and new >= staged bytes. */
        if (a0 < 1 || a0 > (long)SYS_MAX_STAGING || (size_t)a0 < staged_bytes)
            return -SYS_EINVAL;
        capacity = (size_t)a0;          /* rule 16: effective immediately */
        return 0;

    default:
        return -SYS_EINVAL;             /* rule 17: unknown call number */
    }
}
