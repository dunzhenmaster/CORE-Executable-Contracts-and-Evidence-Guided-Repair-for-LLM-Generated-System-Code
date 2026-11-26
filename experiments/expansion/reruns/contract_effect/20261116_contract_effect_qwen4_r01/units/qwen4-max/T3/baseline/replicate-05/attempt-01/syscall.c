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

/* A user pointer is usable only if the whole range lies in the region. */
static int user_range_ok(long addr, size_t len) {
    uintptr_t p = (uintptr_t)addr;
    uintptr_t base = (uintptr_t)user_base;
    if (user_base == NULL || p < base)
        return 0;
    size_t off = (size_t)(p - base);
    return off <= user_size && len <= user_size - off;
}

/* Length field: low 32 bits >= 1, upper 32 bits reserved and zero. */
static int length_ok(long reg, size_t *len) {
    uint64_t v = (uint64_t)reg;
    uint32_t low = (uint32_t)v;
    if ((v >> 32) != 0 || low == 0)
        return 0;
    *len = low;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;
    switch (number) {
    case SYS_PUSH: {
        size_t len;
        if (!length_ok(a1, &len))
            return -SYS_EINVAL;
        if (!user_range_ok(a0, len))
            return -SYS_EFAULT;
        if (len > capacity - staged)
            return -SYS_ENOSPC;
        memcpy(staging + staged, (void *)(uintptr_t)a0, len);
        staged += len;
        return (long)staged;
    }
    case SYS_POP: {
        size_t len;
        if (!length_ok(a1, &len))
            return -SYS_EINVAL;
        if (!user_range_ok(a0, len))
            return -SYS_EFAULT;
        size_t n = len < staged ? len : staged;
        if (n == 0)
            return 0;
        memcpy((void *)(uintptr_t)a0, staging, n);
        staged -= n;
        memmove(staging, staging + n, staged);
        return (long)n;
    }
    case SYS_STAGE_SIZE:
        return (long)staged;
    case SYS_LIMIT:
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        capacity = (size_t)a0;
        if (staged > capacity)
            staged = capacity;
        return 0;
    default:
        return -SYS_EINVAL;
    }
}