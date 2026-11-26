#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* Kernel-side state: one staging buffer, all bookkeeping in statics. */
static unsigned char stage[SYS_MAX_STAGING];
static size_t staged;                       /* bytes currently staged       */
static size_t capacity;                     /* current staging capacity     */
static unsigned char *user_base;            /* registered user region       */
static size_t user_size;                    /* registered user region size  */
static int privileged;                      /* simulated privilege state    */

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

/* Contract rule 3: [a0, a0+len) must lie wholly inside the registered region.
 * Overflow-safe: offset arithmetic is done after proving a0 >= user_base, and
 * lengths never exceed 2^32-1, so the comparisons below cannot wrap. */
static int user_range_ok(long a0, size_t len) {
    uintptr_t a = (uintptr_t)a0;
    uintptr_t b = (uintptr_t)user_base;
    if (a < b) return 0;
    size_t off = (size_t)(a - b);
    if (off > user_size) return 0;
    if (len > user_size - off) return 0;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;

    switch (number) {
    case SYS_PUSH:
    case SYS_POP: {
        /* Length field: 32-bit unsigned in the low half; the upper half is
         * reserved and must be zero, and the length must be at least 1. */
        unsigned long long v = (unsigned long long)a1;
        if (v > 0xFFFFFFFFULL) return -SYS_EINVAL;
        size_t len = (size_t)(uint32_t)v;
        if (len == 0) return -SYS_EINVAL;

        if (!user_range_ok(a0, len)) return -SYS_EFAULT;

        if (number == SYS_PUSH) {
            /* Rule 4: reject before copying, never partially copy. */
            if (len > capacity - staged) return -SYS_ENOSPC;
            memcpy(stage + staged, (const void *)(uintptr_t)a0, len);
            staged += len;
            return (long)staged;
        } else {
            /* Rule 9: empty staging is a successful no-op, like read(). */
            if (staged == 0) return 0;
            size_t n = len < staged ? len : staged;
            /* Rule 10: FIFO -- copy the oldest bytes to the front of the
             * user range, shift the remainder down. */
            memcpy((void *)(uintptr_t)a0, stage, n);
            if (n < staged) memmove(stage, stage + n, staged - n);
            staged -= n;
            return (long)n;
        }
    }

    case SYS_STAGE_SIZE:
        /* Rule 13: ignore a0..a2. */
        return (long)staged;

    case SYS_LIMIT: {
        /* Rule 14: privilege first; state unchanged on failure. */
        if (!privileged) return -SYS_EPERM;
        unsigned long long v = (unsigned long long)a0;
        if (v < 1 || v > SYS_MAX_STAGING) return -SYS_EINVAL;
        size_t nc = (size_t)v;
        /* Rule 15: new capacity must not be below the staged count. */
        if (nc < staged) return -SYS_EINVAL;
        capacity = nc;
        return 0;
    }

    default:
        /* Rule 17: unknown call number. */
        return -SYS_EINVAL;
    }
}
