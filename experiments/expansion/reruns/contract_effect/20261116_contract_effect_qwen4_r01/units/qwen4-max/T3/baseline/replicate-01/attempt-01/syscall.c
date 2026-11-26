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

static int user_range_ok(long addr, size_t len) {
    if (user_base == NULL || user_size == 0) return 0;
    uintptr_t p = (uintptr_t)addr;
    uintptr_t b = (uintptr_t)user_base;
    if (p < b) return 0;
    size_t off = (size_t)(p - b);
    return len <= user_size && off <= user_size - len;
}

static long decode_length(long a1, size_t *len) {
    unsigned long raw = (unsigned long)a1;
    if ((raw >> 32) != 0) return -SYS_EINVAL;
    unsigned long low = raw & 0xFFFFFFFFUL;
    if (low == 0) return -SYS_EINVAL;
    *len = (size_t)low;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        size_t len;
        long err = decode_length(a1, &len);
        if (err) return err;
        if (!user_range_ok(a0, len)) return -SYS_EFAULT;
        if (len > capacity - staged) return -SYS_ENOSPC;
        memcpy(staging + staged, (unsigned char *)(uintptr_t)a0, len);
        staged += len;
        return (long)staged;
    }
    case SYS_POP: {
        size_t len;
        long err = decode_length(a1, &len);
        if (err) return err;
        if (!user_range_ok(a0, len)) return -SYS_EFAULT;
        size_t n = len < staged ? len : staged;
        if (n > 0) {
            memcpy((unsigned char *)(uintptr_t)a0, staging, n);
            memmove(staging, staging + n, staged - n);
            staged -= n;
        }
        return (long)n;
    }
    case SYS_STAGE_SIZE:
        return (long)staged;
    case SYS_LIMIT: {
        if (!privileged) return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING) return -SYS_EINVAL;
        capacity = (size_t)a0;
        if (staged > capacity) staged = capacity;
        return 0;
    }
    default:
        return -SYS_EINVAL;
    }
}