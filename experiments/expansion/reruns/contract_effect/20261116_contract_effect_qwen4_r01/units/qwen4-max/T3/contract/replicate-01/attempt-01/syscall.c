#include "syscall.h"

#include <stdint.h>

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

/* Validates a length register: low 32 bits only, at least 1. */
static int check_length(long a1, uint32_t *out) {
    unsigned long raw = (unsigned long)a1;
    if ((raw >> 32) != 0) return -SYS_EINVAL;
    uint32_t len = (uint32_t)raw;
    if (len == 0) return -SYS_EINVAL;
    *out = len;
    return 0;
}

/* Whole [ptr, ptr+len) must lie inside the registered region. */
static int check_range(long a0, uint32_t len, unsigned char **out) {
    if (user_base == NULL || user_size == 0) return -SYS_EFAULT;
    uintptr_t p = (uintptr_t)a0;
    uintptr_t b = (uintptr_t)user_base;
    if (p < b) return -SYS_EFAULT;
    uintptr_t off = p - b;
    if ((size_t)len > user_size || off > user_size - (size_t)len)
        return -SYS_EFAULT;
    *out = user_base + off;
    return 0;
}

static long do_push(long a0, long a1) {
    uint32_t len;
    int err = check_length(a1, &len);
    if (err) return err;
    unsigned char *src;
    err = check_range(a0, len, &src);
    if (err) return err;
    if ((size_t)len > capacity - staged) return -SYS_ENOSPC;
    for (uint32_t i = 0; i < len; i++) staging[staged + i] = src[i];
    staged += len;
    return (long)staged;
}

static long do_pop(long a0, long a1) {
    uint32_t len;
    int err = check_length(a1, &len);
    if (err) return err;
    unsigned char *dst;
    err = check_range(a0, len, &dst);
    if (err) return err;
    if (staged == 0) return 0;
    size_t n = (size_t)len < staged ? (size_t)len : staged;
    for (size_t i = 0; i < n; i++) dst[i] = staging[i];
    for (size_t i = n; i < staged; i++) staging[i - n] = staging[i];
    staged -= n;
    return (long)n;
}

static long do_limit(long a0) {
    if (!privileged) return -SYS_EPERM;
    if (a0 < 1 || a0 > SYS_MAX_STAGING) return -SYS_EINVAL;
    if ((size_t)a0 < staged) return -SYS_EINVAL;
    capacity = (size_t)a0;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;
    switch (number) {
    case SYS_PUSH:       return do_push(a0, a1);
    case SYS_POP:        return do_pop(a0, a1);
    case SYS_STAGE_SIZE: return (long)staged;
    case SYS_LIMIT:      return do_limit(a0);
    default:             return -SYS_EINVAL;
    }
}