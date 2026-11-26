#include "syscall.h"

#include <stdint.h>
#include <string.h>

static unsigned char staging[SYS_MAX_STAGING];
static size_t staged;
static size_t capacity = SYS_DEFAULT_STAGING;

static unsigned char *user_base;
static size_t user_size;

static int privileged;

void sys_init(unsigned char *base, size_t size) {
    user_base = base;
    user_size = size;
    staged = 0;
    capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on) {
    privileged = on ? 1 : 0;
}

static int user_range_ok(long addr, uint32_t len) {
    uintptr_t p = (uintptr_t)addr;
    uintptr_t base = (uintptr_t)user_base;
    if (user_size == 0 || p < base) return 0;
    return (size_t)(p - base) <= user_size && len <= user_size - (size_t)(p - base);
}

static int length_ok(long reg, uint32_t *len) {
    uint64_t u = (uint64_t)reg;
    if ((u >> 32) != 0) return 0;
    *len = (uint32_t)u;
    return *len >= 1;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;
    uint32_t len;

    switch (number) {
    case SYS_PUSH:
        if (!length_ok(a1, &len)) return -SYS_EINVAL;
        if (!user_range_ok(a0, len)) return -SYS_EFAULT;
        if (len > capacity - staged) return -SYS_ENOSPC;
        memcpy(staging + staged, (const void *)(uintptr_t)a0, len);
        staged += len;
        return (long)staged;

    case SYS_POP: {
        if (!length_ok(a1, &len)) return -SYS_EINVAL;
        if (!user_range_ok(a0, len)) return -SYS_EFAULT;
        size_t n = len < staged ? len : staged;
        if (n == 0) return 0;
        memcpy((void *)(uintptr_t)a0, staging, n);
        staged -= n;
        memmove(staging, staging + n, staged);
        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)staged;

    case SYS_LIMIT:
        if (!privileged) return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING) return -SYS_EINVAL;
        if ((size_t)a0 < staged) return -SYS_EINVAL;
        capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}