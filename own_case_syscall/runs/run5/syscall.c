/*
 * Simulated syscall layer over an explicit user address space.
 *
 * Implements sys_init, sys_env_set_privileged and sys_call (SYS_PUSH,
 * SYS_POP, SYS_STAGE_SIZE, SYS_LIMIT) as declared in syscall.h.
 *
 * All state is kept in file-static storage owned by this layer; no dynamic
 * allocation, no threads, and memory is only ever touched in the staging
 * buffer or the caller-registered user region.
 */

#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* --- layer state ------------------------------------------------------- */

static unsigned char *g_user_base;      /* start of the registered region  */
static size_t         g_user_size;      /* its length in bytes             */

static unsigned char  g_stage[SYS_MAX_STAGING];  /* kernel-side staging    */
static size_t         g_stage_len;      /* bytes currently staged (n)      */
static size_t         g_capacity;       /* current staging capacity        */

static int            g_privileged;     /* simulated ambient privilege     */

/* --- helpers ----------------------------------------------------------- */

/*
 * A user pointer travels through the ABI as a raw address.  The range
 * [addr, addr+len) is usable only if it lies entirely inside the registered
 * region.  NULL (or any address below the base) is never usable, even for a
 * zero-length range.
 */
static int user_range_ok(long addr, unsigned long len)
{
    uintptr_t p;
    uintptr_t base;
    unsigned long off;

    if (g_user_base == NULL)
        return 0;

    p    = (uintptr_t)addr;
    base = (uintptr_t)g_user_base;

    if (p < base)
        return 0;

    off = (unsigned long)(p - base);
    if (off > g_user_size)              /* includes one-past-the-end (len 0) */
        return 0;

    if (len > (unsigned long)g_user_size - off)
        return 0;                       /* end address overflows the region  */

    return 1;
}

/*
 * Decode the length register shared by SYS_PUSH / SYS_POP: a 32-bit unsigned
 * value in the low half; the upper half is reserved and must be zero.
 * Returns 0 on success and stores the length, or -SYS_EINVAL otherwise.
 */
static int decode_length(long reg, unsigned long *out)
{
    unsigned long raw = (unsigned long)reg;

    if ((raw >> 32) != 0)
        return -SYS_EINVAL;

    *out = (unsigned long)(uint32_t)raw;
    return 0;
}

/* --- public API -------------------------------------------------------- */

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;

    /* reset the staging state: empty queue, default capacity */
    g_stage_len = 0;
    g_capacity  = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    g_privileged = (on != 0);
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        unsigned long len;
        int err = decode_length(a1, &len);
        if (err != 0)
            return err;

        if (!user_range_ok(a0, len))
            return -SYS_EFAULT;

        if (len > (unsigned long)(g_capacity - g_stage_len))
            return -SYS_ENOSPC;

        if (len != 0)
            memcpy(g_stage + g_stage_len, (const void *)(uintptr_t)a0, len);
        g_stage_len += len;

        return (long)g_stage_len;
    }

    case SYS_POP: {
        unsigned long len;
        unsigned long n;
        int err = decode_length(a1, &len);
        if (err != 0)
            return err;

        /* the whole destination range must be usable user memory */
        if (!user_range_ok(a0, len))
            return -SYS_EFAULT;

        n = (len < g_stage_len) ? len : g_stage_len;    /* FIFO: head first */

        if (n != 0) {
            memcpy((void *)(uintptr_t)a0, g_stage, n);
            memmove(g_stage, g_stage + n, g_stage_len - n);
            g_stage_len -= n;
        }

        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)g_stage_len;

    case SYS_LIMIT: {
        unsigned long cap;

        if (!g_privileged)
            return -SYS_EPERM;

        if (a0 < 0)
            return -SYS_EINVAL;

        cap = (unsigned long)a0;
        if (cap > (unsigned long)SYS_MAX_STAGING)
            return -SYS_EINVAL;

        /* shrinking below the data already staged is not a valid argument */
        if (cap < (unsigned long)g_stage_len)
            return -SYS_EINVAL;

        g_capacity = (size_t)cap;
        return 0;
    }

    default:
        return -SYS_EINVAL;
    }
}
