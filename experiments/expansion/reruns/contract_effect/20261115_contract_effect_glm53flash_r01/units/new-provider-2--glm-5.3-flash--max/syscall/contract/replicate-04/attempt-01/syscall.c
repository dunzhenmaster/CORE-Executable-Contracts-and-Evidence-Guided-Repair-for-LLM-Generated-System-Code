#include "syscall.h"

#include <stdint.h>

/*
 * Simulated syscall layer (contract.md rules 1-21).
 *
 * All state lives in statics owned by this module: one fixed kernel-side
 * staging buffer (byte queue, FIFO), the registered user region, the current
 * staging capacity, and the simulated environment privilege bit. No system
 * allocator, no threads, no signals, no atomics; no memory outside the
 * staging buffer and the registered user region is ever touched (rule 21).
 */

static unsigned char staging[SYS_MAX_STAGING]; /* kernel-side byte queue   */
static size_t staged_count;                    /* bytes currently queued   */
static size_t staging_capacity;                /* current capacity limit   */
static unsigned char *region_base;             /* registered user region   */
static size_t region_size;
static int env_privileged;                     /* ambient environment bit  */

void sys_init(unsigned char *user_base, size_t user_size)
{
    /* Rule 19: register the region and reset all kernel-side state.
     * base == NULL or size == 0 leaves the region unregistered. */
    region_base = user_base;
    region_size = (user_base == NULL) ? 0 : user_size;
    staged_count = 0;
    staging_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    env_privileged = on ? 1 : 0;
}

/*
 * Rules 3/8/19: [addr, addr+len) must lie wholly inside the registered user
 * region (covers NULL, outside, past the end, and addr+len overflow via
 * unsigned arithmetic). Returns the offset of addr within the region, or
 * -SYS_EFAULT.
 */
static long resolve_user_range(long addr, unsigned long len, size_t *off)
{
    unsigned long base = (unsigned long)(uintptr_t)region_base;
    unsigned long size = (unsigned long)region_size;
    unsigned long uaddr = (unsigned long)addr;
    unsigned long rel;

    if (region_base == NULL || region_size == 0)
        return -SYS_EFAULT;
    if (uaddr < base)
        return -SYS_EFAULT;
    rel = uaddr - base;
    if (rel > size)
        return -SYS_EFAULT;
    if (len > size - rel)
        return -SYS_EFAULT;
    *off = (size_t)rel;
    return 0;
}

/*
 * Rules 1/2/7: the length register carries a 32-bit unsigned value in its low
 * half; bits outside the low half must be zero (no silent truncation) and the
 * value must be at least 1. Otherwise -SYS_EINVAL.
 */
static long check_length_field(long a1, size_t *len)
{
    unsigned long raw = (unsigned long)a1;

    if ((raw >> 32) != 0)
        return -SYS_EINVAL;
    if (raw == 0)
        return -SYS_EINVAL;
    *len = (size_t)raw;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        size_t len, off, i;
        long rc = check_length_field(a1, &len);
        if (rc != 0)
            return rc;                          /* rules 1-2 */
        rc = resolve_user_range(a0, (unsigned long)len, &off);
        if (rc != 0)
            return rc;                          /* rule 3 */
        if (len > staging_capacity - staged_count)
            return -SYS_ENOSPC;                 /* rule 4: checked before any copy */
        for (i = 0; i < len; i++)               /* rule 5: append at the tail */
            staging[staged_count + i] = region_base[off + i];
        staged_count += len;                    /* rule 6: user memory untouched */
        return (long)staged_count;              /* rule 5: staged size after */
    }

    case SYS_POP: {
        size_t len, off, n, i;
        long rc = check_length_field(a1, &len);
        if (rc != 0)
            return rc;                          /* rule 7 */
        rc = resolve_user_range(a0, (unsigned long)len, &off);
        if (rc != 0)
            return rc;                          /* rule 8 (write direction) */
        if (staged_count == 0)
            return 0;                           /* rule 9: empty queue is success 0 */
        n = (len < staged_count) ? len : staged_count;
        for (i = 0; i < n; i++)                 /* rule 10: FIFO from the head */
            region_base[off + i] = staging[i];
        for (i = n; i < staged_count; i++)      /* remaining bytes shift forward */
            staging[i - n] = staging[i];
        staged_count -= n;
        return (long)n;                         /* rules 10-12 */
    }

    case SYS_STAGE_SIZE:
        return (long)staged_count;              /* rule 13: a0..a2 ignored */

    case SYS_LIMIT: {
        long ncap = a0;
        if (!env_privileged)
            return -SYS_EPERM;                  /* rule 14: state unchanged */
        if (ncap < 1 || ncap > (long)SYS_MAX_STAGING ||
            (size_t)ncap < staged_count)
            return -SYS_EINVAL;                 /* rule 15: state unchanged */
        staging_capacity = (size_t)ncap;        /* rule 16: effective at once */
        return 0;
    }

    default:
        return -SYS_EINVAL;                     /* rule 17 */
    }
}
