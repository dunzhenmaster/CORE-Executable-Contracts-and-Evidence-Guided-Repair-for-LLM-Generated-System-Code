#include "syscall.h"

#include <stdint.h>

static unsigned char *g_user_base;
static size_t g_user_size;
static unsigned char g_staging[SYS_MAX_STAGING];
static size_t g_staged;
static size_t g_capacity;
static int g_privileged;

void sys_init(unsigned char *user_base, size_t user_size) {
    g_user_base = user_base;
    g_user_size = user_size;
    g_staged = 0;
    g_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on) {
    g_privileged = on ? 1 : 0;
}

/* Validates the length field ABI: low 32 bits only, at least 1. */
static int length_field(long a1, uint32_t *out_len) {
    uint64_t raw = (uint64_t)a1;
    if ((raw >> 32) != 0) return -SYS_EINVAL;
    uint32_t len = (uint32_t)raw;
    if (len == 0) return -SYS_EINVAL;
    *out_len = len;
    return 0;
}

/* Whole [ptr, ptr+len) must lie inside the registered region; overflow-safe. */
static int user_range_ok(long a0, uint32_t len) {
    if (g_user_base == NULL || g_user_size == 0) return 0;
    uintptr_t ptr = (uintptr_t)a0;
    uintptr_t base = (uintptr_t)g_user_base;
    if (ptr < base) return 0;
    uintptr_t off = ptr - base;
    if (off > g_user_size) return 0;
    if ((uint64_t)len > (uint64_t)(g_user_size - off)) return 0;
    return 1;
}

static long do_push(long a0, long a1) {
    uint32_t len;
    int err = length_field(a1, &len);
    if (err) return err;
    if (!user_range_ok(a0, len)) return -SYS_EFAULT;
    if ((size_t)len > g_capacity - g_staged) return -SYS_ENOSPC;
    const unsigned char *src = (const unsigned char *)(uintptr_t)a0;
    for (uint32_t i = 0; i < len; i++) {
        g_staging[g_staged + i] = src[i];
    }
    g_staged += len;
    return (long)g_staged;
}

static long do_pop(long a0, long a1) {
    uint32_t len;
    int err = length_field(a1, &len);
    if (err) return err;
    if (!user_range_ok(a0, len)) return -SYS_EFAULT;
    if (g_staged == 0) return 0;
    size_t n = (size_t)len < g_staged ? (size_t)len : g_staged;
    unsigned char *dst = (unsigned char *)(uintptr_t)a0;
    for (size_t i = 0; i < n; i++) {
        dst[i] = g_staging[i];
    }
    size_t remaining = g_staged - n;
    for (size_t i = 0; i < remaining; i++) {
        g_staging[i] = g_staging[n + i];
    }
    g_staged = remaining;
    return (long)n;
}

static long do_limit(long a0) {
    if (!g_privileged) return -SYS_EPERM;
    if (a0 < 1 || a0 > SYS_MAX_STAGING) return -SYS_EINVAL;
    if ((size_t)a0 < g_staged) return -SYS_EINVAL;
    g_capacity = (size_t)a0;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;
    switch (number) {
        case SYS_PUSH:       return do_push(a0, a1);
        case SYS_POP:        return do_pop(a0, a1);
        case SYS_STAGE_SIZE: return (long)g_staged;
        case SYS_LIMIT:      return do_limit(a0);
        default:             return -SYS_EINVAL;
    }
}