/*
 * Simulated syscall layer (see syscall.h for the model and the ABI).
 *
 * All layer state is kept in statics: the registered user region, a fixed
 * kernel-side staging buffer used as a FIFO byte queue, the current staging
 * capacity and the emulated privilege flag.  No allocation, no threads.
 */

#include "syscall.h"

#include <stdint.h>
#include <string.h>

static struct sys_state {
    unsigned char *base;                 /* start of the user region        */
    size_t         size;                 /* length of the user region       */
    unsigned char  buf[SYS_MAX_STAGING]; /* kernel staging buffer (FIFO)    */
    size_t         staged;               /* bytes currently staged          */
    size_t         capacity;             /* staging capacity (<= MAX)       */
    int            privileged;           /* emulated CPU privilege state    */
} sys;

/* Reset the layer state.  Called once before any other function. */
void sys_init(unsigned char *user_base, size_t user_size)
{
    sys.base = user_base;
    sys.size = user_size;
    sys.staged = 0;
    sys.capacity = SYS_DEFAULT_STAGING;
    sys.privileged = 0;
}

/* Emulate the ambient CPU privilege state. */
void sys_env_set_privileged(int on)
{
    sys.privileged = on ? 1 : 0;
}

/*
 * A raw address is a usable user pointer only when the whole range it
 * designates lies inside the registered region.  Anything else (no region
 * registered, wrap-around, a range crossing either end) is rejected.
 */
static int user_range_ok(long ptr, size_t len)
{
    uintptr_t a;
    uintptr_t b;
    uintptr_t e;

    if (sys.base == NULL)
        return 0;

    b = (uintptr_t)sys.base;
    e = b + sys.size;
    if (e < b)                      /* region descriptor wrapped: unusable  */
        return 0;

    a = (uintptr_t)ptr;
    if (a < b || a > e)
        return 0;
    if (len > (size_t)(e - a))
        return 0;
    return 1;
}

/*
 * The length field is a 32-bit unsigned value in the low half of the
 * register; the upper half is reserved and must be zero.
 */
static int decode_length(long reg, size_t *out)
{
    if ((reg & ~(long)0xffffffffL) != 0)
        return 0;
    *out = (size_t)((unsigned long)reg & 0xffffffffUL);
    return 1;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        size_t len;

        if (!decode_length(a1, &len))
            return -SYS_EINVAL;
        /* the whole declared source range must be usable */
        if (!user_range_ok(a0, len))
            return -SYS_EFAULT;
        /* all-or-nothing: never partially append */
        if (sys.staged > sys.capacity || len > sys.capacity - sys.staged)
            return -SYS_ENOSPC;

        if (len != 0)
            memcpy(sys.buf + sys.staged, (const void *)(uintptr_t)a0, len);
        sys.staged += len;
        return (long)sys.staged;
    }

    case SYS_POP: {
        size_t len;
        size_t n;

        if (!decode_length(a1, &len))
            return -SYS_EINVAL;

        /* take up to `len` bytes from the head of the queue */
        n = len < sys.staged ? len : sys.staged;

        /* only the bytes actually handed back must be a usable range */
        if (!user_range_ok(a0, n))
            return -SYS_EFAULT;

        if (n != 0) {
            memcpy((void *)(uintptr_t)a0, sys.buf, n);
            memmove(sys.buf, sys.buf + n, sys.staged - n);
            sys.staged -= n;
        }
        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)sys.staged;

    case SYS_LIMIT:
        if (!sys.privileged)
            return -SYS_EPERM;
        if (a0 < 0 || (unsigned long)a0 > (unsigned long)SYS_MAX_STAGING)
            return -SYS_EINVAL;
        sys.capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
