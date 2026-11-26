#include "syscall.h"

#include <stdint.h>
#include <string.h>

static unsigned char staging[SYS_MAX_STAGING];
static size_t staging_cap = SYS_DEFAULT_STAGING;
static size_t staged;

static unsigned char *user_base;
static size_t user_size;

static int privileged;

void sys_init(unsigned char *base, size_t size) {
    user_base = base;
    user_size = size;
    staging_cap = SYS_DEFAULT_STAGING;
    staged = 0;
}

void sys_env_set_privileged(int on) {
    privileged = on ? 1 : 0;
}

/* The whole range [addr, addr + len) must lie inside the registered region. */
static unsigned char *user_range(long addr, size_t len) {
    uintptr_t a = (uintptr_t)addr;
    uintptr_t base = (uintptr_t)user_base;

    if (user_base == NULL || a < base)
        return NULL;
    uintptr_t off = a - base;
    if (off > user_size || len > user_size - off)
        return NULL;
    return user_base + off;
}

/* Length field: low 32 bits unsigned, at least 1; upper half must be zero. */
static int decode_length(long reg, size_t *len) {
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
        if (!decode_length(a1, &len))
            return -SYS_EINVAL;
        unsigned char *src = user_range(a0, len);
        if (src == NULL)
            return -SYS_EFAULT;
        if (len > staging_cap - staged)
            return -SYS_ENOSPC;
        memcpy(staging + staged, src, len);
        staged += len;
        return (long)staged;
    }
    case SYS_POP: {
        size_t len;
        if (!decode_length(a1, &len))
            return -SYS_EINVAL;
        unsigned char *dst = user_range(a0, len);
        if (dst == NULL)
            return -SYS_EFAULT;
        size_t n = len < staged ? len : staged;
        memcpy(dst, staging, n);
        staged -= n;
        if (staged > 0)
            memmove(staging, staging + n, staged);
        return (long)n;
    }
    case SYS_STAGE_SIZE:
        return (long)staged;
    case SYS_LIMIT: {
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        if ((size_t)a0 < staged)
            return -SYS_ENOSPC;
        staging_cap = (size_t)a0;
        return 0;
    }
    default:
        return -SYS_EINVAL;
    }
}