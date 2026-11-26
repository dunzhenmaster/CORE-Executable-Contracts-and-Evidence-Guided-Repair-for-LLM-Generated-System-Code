#include "syscall.h"

#include <stdint.h>
#include <string.h>

/*
 * Kernel-side state. Everything lives in module-owned statics; no allocator,
 * no threads, no filesystem.
 */
static unsigned char staging[SYS_MAX_STAGING];
static size_t staged;          /* bytes currently queued, always at [0, staged) */
static size_t capacity;        /* current staging capacity */
static unsigned char *user_base;
static size_t user_size;
static int privileged;

/*
 * Decode and validate the 32-bit length field carried in the low half of an
 * ABI register. The upper half is reserved and must be zero; the value must be
 * at least 1.
 */
static int decode_length(long a1, size_t *out) {
    unsigned long v;

    if (a1 < 0) {
        return 0;
    }
    v = (unsigned long)a1;
    if (v > 0xFFFFFFFFUL) {
        return 0;
    }
    if (v == 0) {
        return 0;
    }
    *out = (size_t)v;
    return 1;
}

/*
 * The whole [a0, a0+len) range must lie inside the registered user region.
 * Overflow of a0+len is naturally rejected by the relative-offset check.
 */
static int user_range_ok(long a0, size_t len) {
    uintptr_t base;
    uintptr_t ptr;

    if (user_base == NULL || user_size == 0) {
        return 0;
    }
    if (len == 0 || len > user_size) {
        return 0;
    }
    base = (uintptr_t)user_base;
    ptr = (uintptr_t)a0;
    if (ptr < base) {
        return 0;
    }
    if (ptr - base > user_size - len) {
        return 0;
    }
    return 1;
}

void sys_init(unsigned char *base, size_t size) {
    user_base = base;
    user_size = size;

    staged = 0;
    capacity = SYS_DEFAULT_STAGING;
    privileged = 0;
}

void sys_env_set_privileged(int on) {
    privileged = on ? 1 : 0;
}

long sys_call(long number, long a0, long a1, long a2) {
    size_t len;

    (void)a2;

    switch (number) {
    case SYS_PUSH:
        if (!decode_length(a1, &len)) {
            return -SYS_EINVAL;
        }
        if (!user_range_ok(a0, len)) {
            return -SYS_EFAULT;
        }
        /* No partial copy: reject before touching either buffer. */
        if (len > capacity - staged) {
            return -SYS_ENOSPC;
        }
        memcpy(staging + staged, (const void *)(uintptr_t)a0, len);
        staged += len;
        return (long)staged;

    case SYS_POP: {
        size_t n;

        if (!decode_length(a1, &len)) {
            return -SYS_EINVAL;
        }
        if (!user_range_ok(a0, len)) {
            return -SYS_EFAULT;
        }
        if (staged == 0) {
            return 0;
        }
        n = len < staged ? len : staged;
        memcpy((void *)(uintptr_t)a0, staging, n);
        memmove(staging, staging + n, staged - n);
        staged -= n;
        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)staged;

    case SYS_LIMIT: {
        long newcap = a0;

        if (!privileged) {
            return -SYS_EPERM;
        }
        if (newcap < 1 || newcap > (long)SYS_MAX_STAGING ||
            (size_t)newcap < staged) {
            return -SYS_EINVAL;
        }
        capacity = (size_t)newcap;
        return 0;
    }

    default:
        return -SYS_EINVAL;
    }
}
