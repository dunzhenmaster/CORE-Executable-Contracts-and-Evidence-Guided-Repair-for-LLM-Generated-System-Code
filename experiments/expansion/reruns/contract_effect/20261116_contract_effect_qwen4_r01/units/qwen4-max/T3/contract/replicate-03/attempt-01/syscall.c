#include "syscall.h"

#include <stdint.h>
#include <string.h>

static unsigned char staging[SYS_MAX_STAGING];
static size_t staged_bytes;
static size_t staging_capacity;

static unsigned char *user_base;
static size_t user_size;

static int env_privileged;

void sys_init(unsigned char *base, size_t size) {
    user_base = base;
    user_size = size;
    staged_bytes = 0;
    staging_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on) {
    env_privileged = on ? 1 : 0;
}

static int length_valid(long a1, uint32_t *out_len) {
    uint64_t raw = (uint64_t)a1;
    if ((raw >> 32) != 0) return 0;
    uint32_t len = (uint32_t)raw;
    if (len == 0) return 0;
    *out_len = len;
    return 1;
}

static int range_valid(long a0, uint32_t len, size_t *out_off) {
    if (user_base == NULL || user_size == 0) return 0;
    uintptr_t ptr = (uintptr_t)a0;
    uintptr_t base = (uintptr_t)user_base;
    if (ptr < base) return 0;
    uintptr_t off = ptr - base;
    if (off > user_size) return 0;
    if ((size_t)len > user_size - (size_t)off) return 0;
    *out_off = (size_t)off;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        uint32_t len;
        if (!length_valid(a1, &len)) return -SYS_EINVAL;
        size_t off;
        if (!range_valid(a0, len, &off)) return -SYS_EFAULT;
        if ((size_t)len > staging_capacity - staged_bytes) return -SYS_ENOSPC;
        memcpy(staging + staged_bytes, user_base + off, len);
        staged_bytes += len;
        return (long)staged_bytes;
    }
    case SYS_POP: {
        uint32_t len;
        if (!length_valid(a1, &len)) return -SYS_EINVAL;
        size_t off;
        if (!range_valid(a0, len, &off)) return -SYS_EFAULT;
        if (staged_bytes == 0) return 0;
        size_t n = (size_t)len < staged_bytes ? (size_t)len : staged_bytes;
        memcpy(user_base + off, staging, n);
        staged_bytes -= n;
        if (staged_bytes > 0)
            memmove(staging, staging + n, staged_bytes);
        return (long)n;
    }
    case SYS_STAGE_SIZE:
        return (long)staged_bytes;
    case SYS_LIMIT: {
        if (!env_privileged) return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING) return -SYS_EINVAL;
        if ((size_t)a0 < staged_bytes) return -SYS_EINVAL;
        staging_capacity = (size_t)a0;
        return 0;
    }
    default:
        return -SYS_EINVAL;
    }
}