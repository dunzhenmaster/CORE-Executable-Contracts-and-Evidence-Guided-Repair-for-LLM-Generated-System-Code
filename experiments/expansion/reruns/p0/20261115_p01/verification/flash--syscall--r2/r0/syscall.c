#include "syscall.h"

#include <stdint.h>
#include <string.h>

/*
 * All state lives in this module. The staging buffer is a FIFO byte queue
 * that always keeps its contents at the front of `staging`.
 */
static unsigned char staging[SYS_MAX_STAGING];
static size_t staged;              /* bytes currently queued            */
static size_t capacity;            /* current staging capacity          */

static uintptr_t region_base;      /* start of the registered region    */
static size_t region_size;         /* size of the registered region     */

static int privileged;             /* simulated ambient privilege state */

/* Validate the 64-bit length register: low 32 bits hold the length, the
 * upper 32 bits must be zero, and the length itself must be at least 1. */
static int decode_length(long value, uint32_t *out)
{
    uint64_t raw = (uint64_t)value;
    uint32_t len;

    if ((raw >> 32) != 0)
        return 0;
    len = (uint32_t)raw;
    if (len == 0)
        return 0;
    *out = len;
    return 1;
}

/* A user range is usable only if the whole [ptr, ptr+len) range lies inside
 * the registered region. The subtraction form avoids wrap-around. */
static int user_range_ok(uintptr_t ptr, size_t len)
{
    uintptr_t off;

    if (region_size == 0)
        return 0;
    if (ptr < region_base)
        return 0;
    off = ptr - region_base;
    if (off >= region_size)
        return 0;
    if (len > region_size - off)
        return 0;
    return 1;
}

void sys_init(unsigned char *user_base, size_t user_size)
{
    region_base = (uintptr_t)user_base;
    region_size = user_base ? user_size : 0;
    staged = 0;
    capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    privileged = on ? 1 : 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        uint32_t len;

        if (!decode_length(a1, &len))
            return -SYS_EINVAL;
        if (!user_range_ok((uintptr_t)a0, (size_t)len))
            return -SYS_EFAULT;
        if (staged > capacity || (size_t)len > capacity - staged)
            return -SYS_ENOSPC;
        memcpy(staging + staged, (const void *)(uintptr_t)a0, (size_t)len);
        staged += (size_t)len;
        return (long)staged;
    }

    case SYS_POP: {
        uint32_t len;
        size_t n;

        if (!decode_length(a1, &len))
            return -SYS_EINVAL;
        if (!user_range_ok((uintptr_t)a0, (size_t)len))
            return -SYS_EFAULT;
        n = (size_t)len < staged ? (size_t)len : staged;
        if (n != 0) {
            memcpy((void *)(uintptr_t)a0, staging, n);
            if (n < staged)
                memmove(staging, staging + n, staged - n);
            staged -= n;
        }
        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)staged;

    case SYS_LIMIT:
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        /* The new capacity must still be able to hold everything that is
         * already staged; otherwise the staged-size invariant breaks and
         * subsequent pushes fail against a capacity that no longer fits
         * the queued bytes. */
        if ((size_t)a0 < staged)
            return -SYS_ENOSPC;
        capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
