#include "syscall.h"

#include <stdint.h>
#include <string.h>

static unsigned char staging[SYS_MAX_STAGING];
static size_t staged_bytes;
static size_t staging_capacity = SYS_DEFAULT_STAGING;

static unsigned char *user_base;
static size_t user_size;

static int privileged;

void sys_init(unsigned char *base, size_t size) {
    user_base = base;
    user_size = size;
    staged_bytes = 0;
    staging_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on) {
    privileged = on ? 1 : 0;
}

/* Validate the length field: 32-bit unsigned in the low half, upper bits zero,
 * at least 1. */
static int length_valid(long field, size_t *out_len) {
    if (field < 1 || ((unsigned long)field >> 32) != 0)
        return 0;
    *out_len = (size_t)(unsigned long)field;
    return 1;
}

/* The whole [ptr, ptr+len) range must lie inside the registered region.
 * Comparisons are done without pointer arithmetic that could overflow. */
static int range_valid(long ptr, size_t len, size_t *out_off) {
    uintptr_t p = (uintptr_t)ptr;
    uintptr_t base = (uintptr_t)user_base;

    if (user_base == NULL || user_size == 0)
        return 0;
    if (p < base)
        return 0;
    uintptr_t off = p - base;
    if (off > user_size || len > user_size - off)
        return 0;
    *out_off = (size_t)off;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        size_t len, off;
        if (!length_valid(a1, &len))
            return -SYS_EINVAL;
        if (!range_valid(a0, len, &off))
            return -SYS_EFAULT;
        if (len > staging_capacity - staged_bytes)
            return -SYS_ENOSPC;
        memcpy(staging + staged_bytes, user_base + off, len);
        staged_bytes += len;
        return (long)staged_bytes;
    }
    case SYS_POP: {
        size_t len, off;
        if (!length_valid(a1, &len))
            return -SYS_EINVAL;
        if (!range_valid(a0, len, &off))
            return -SYS_EFAULT;
        if (staged_bytes == 0)
            return 0;
        size_t n = len < staged_bytes ? len : staged_bytes;
        memcpy(user_base + off, staging, n);
        staged_bytes -= n;
        if (staged_bytes > 0)
            memmove(staging, staging + n, staged_bytes);
        return (long)n;
    }
    case SYS_STAGE_SIZE:
        return (long)staged_bytes;
    case SYS_LIMIT: {
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING || (size_t)a0 < staged_bytes)
            return -SYS_EINVAL;
        staging_capacity = (size_t)a0;
        return 0;
    }
    default:
        return -SYS_EINVAL;
    }
}