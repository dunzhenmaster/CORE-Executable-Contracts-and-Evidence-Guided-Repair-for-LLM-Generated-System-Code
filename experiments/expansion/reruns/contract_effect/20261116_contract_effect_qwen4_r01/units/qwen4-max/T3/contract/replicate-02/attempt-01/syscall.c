#include "syscall.h"

#include <stdint.h>
#include <string.h>

static unsigned char staging[SYS_MAX_STAGING];
static size_t staged;
static size_t capacity;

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

/* Validate the 32-bit length field: reserved upper bits must be zero, len >= 1. */
static int check_length(long a1, uint32_t *out) {
    uint64_t raw = (uint64_t)a1;
    if ((raw >> 32) != 0) return -SYS_EINVAL;
    uint32_t len = (uint32_t)raw;
    if (len == 0) return -SYS_EINVAL;
    *out = len;
    return 0;
}

/* The whole [ptr, ptr+len) range must lie inside the registered region. */
static int check_range(long a0, uint32_t len) {
    if (user_base == NULL || user_size == 0) return -SYS_EFAULT;
    uintptr_t p = (uintptr_t)a0;
    uintptr_t base = (uintptr_t)user_base;
    if (p < base) return -SYS_EFAULT;
    if ((size_t)len > user_size) return -SYS_EFAULT;
    if ((size_t)(p - base) > user_size - (size_t)len) return -SYS_EFAULT;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        uint32_t len;
        int err = check_length(a1, &len);
        if (err) return err;
        err = check_range(a0, len);
        if (err) return err;
        if ((size_t)len > capacity - staged) return -SYS_ENOSPC;
        memcpy(staging + staged, (const unsigned char *)(uintptr_t)a0, len);
        staged += len;
        return (long)staged;
    }
    case SYS_POP: {
        uint32_t len;
        int err = check_length(a1, &len);
        if (err) return err;
        err = check_range(a0, len);
        if (err) return err;
        if (staged == 0) return 0;
        size_t n = (size_t)len < staged ? (size_t)len : staged;
        memcpy((unsigned char *)(uintptr_t)a0, staging, n);
        staged -= n;
        if (staged > 0) memmove(staging, staging + n, staged);
        return (long)n;
    }
    case SYS_STAGE_SIZE:
        return (long)staged;
    case SYS_LIMIT: {
        if (!privileged) return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING) return -SYS_EINVAL;
        if ((size_t)a0 < staged) return -SYS_EINVAL;
        capacity = (size_t)a0;
        return 0;
    }
    default:
        return -SYS_EINVAL;
    }
}