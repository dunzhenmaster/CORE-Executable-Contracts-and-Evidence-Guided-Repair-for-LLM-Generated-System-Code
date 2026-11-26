#include "syscall.h"

#include <stdint.h>
#include <string.h>

/*
 * Simulated syscall layer.
 *
 * Kernel-side state (all static, no allocator, no threads):
 *   - one staging buffer implemented as a byte queue packed at the front of a
 *     fixed array of SYS_MAX_STAGING bytes (head is always index 0; POP shifts
 *     the remainder forward);
 *   - the registered user address space [user_base, user_base + user_size);
 *   - a simulated ambient privilege bit used only by SYS_LIMIT.
 */

static unsigned char staging[SYS_MAX_STAGING];
static size_t staged_count;      /* bytes currently in the queue            */
static size_t staging_capacity;  /* current capacity limit (<= SYS_MAX_STAGING) */

static unsigned char *user_base; /* registered user region                  */
static size_t user_size;

static int env_privileged;       /* environment simulation, not part of ABI */

void sys_init(unsigned char *base, size_t size)
{
    user_base = base;
    user_size = size;
    staged_count = 0;
    staging_capacity = SYS_DEFAULT_STAGING;
    /* The privilege bit belongs to the environment simulation; the contract
     * leaves unspecified whether init resets it, so it is left untouched. */
}

void sys_env_set_privileged(int on)
{
    env_privileged = (on != 0);
}

/*
 * Decode the length register: the value is a 32-bit unsigned length carried in
 * the low half of the word. Bits above the low 32 must be zero (no silent
 * truncation) and the length field must be at least 1.
 * Returns 0 on success, -SYS_EINVAL on violation; *len_out gets the length.
 */
static long decode_length(long raw, unsigned long *len_out)
{
    if (((unsigned long)raw >> 32) != 0)
        return -SYS_EINVAL;
    *len_out = (unsigned long)raw & 0xFFFFFFFFUL;
    if (*len_out == 0)
        return -SYS_EINVAL;
    return 0;
}

/*
 * A raw address is a usable user pointer only if the whole [ptr, ptr+len)
 * range lies inside the registered region. Rejects NULL, addresses outside or
 * straddling the region end, and ptr+len wraparound. With no registered
 * region (base == NULL or size == 0) every range fails, so pointer-taking
 * calls yield -SYS_EFAULT there.
 */
static int user_range_ok(long ptr, unsigned long len)
{
    uintptr_t start = (uintptr_t)ptr;
    uintptr_t end = start + len;
    uintptr_t lo = (uintptr_t)user_base;
    uintptr_t hi = lo + (uintptr_t)user_size; /* one past the region end */

    if (end < start) /* address arithmetic wrapped around */
        return 0;
    if (start < lo || end > hi)
        return 0;
    return 1;
}

static unsigned char *user_ptr(long ptr)
{
    return (unsigned char *)(uintptr_t)ptr;
}

long sys_call(long number, long a0, long a1, long a2)
{
    unsigned long len;
    long rc;

    (void)a2; /* no call takes a third argument */

    switch (number) {
    case SYS_PUSH:
        /* order: length field, pointer validity, staging space; every check
         * happens before any copy, so failures leave all state untouched */
        rc = decode_length(a1, &len);
        if (rc != 0)
            return rc;
        if (!user_range_ok(a0, len))
            return -SYS_EFAULT;
        if ((size_t)len > staging_capacity - staged_count)
            return -SYS_ENOSPC;
        /* append at the tail; the user region is only read */
        memmove(staging + staged_count, user_ptr(a0), (size_t)len);
        staged_count += (size_t)len;
        return (long)staged_count;

    case SYS_POP:
        rc = decode_length(a1, &len);
        if (rc != 0)
            return rc;
        if (!user_range_ok(a0, len))
            return -SYS_EFAULT;
        if (staged_count == 0)
            return 0; /* empty queue: no-op success, like read() at EOF */
        {
            size_t n = (size_t)len;
            if (n > staged_count)
                n = staged_count;
            /* FIFO: copy the oldest n bytes to the front of [a0, a0+len),
             * then drop them from the head; only n user bytes are written */
            memmove(user_ptr(a0), staging, n);
            memmove(staging, staging + n, staged_count - n);
            staged_count -= n;
            return (long)n;
        }

    case SYS_STAGE_SIZE:
        return (long)staged_count; /* a0..a2 ignored */

    case SYS_LIMIT:
        if (!env_privileged)
            return -SYS_EPERM; /* state unchanged */
        if (a0 < 1 || a0 > (long)SYS_MAX_STAGING || (size_t)a0 < staged_count)
            return -SYS_EINVAL; /* state unchanged */
        staging_capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
