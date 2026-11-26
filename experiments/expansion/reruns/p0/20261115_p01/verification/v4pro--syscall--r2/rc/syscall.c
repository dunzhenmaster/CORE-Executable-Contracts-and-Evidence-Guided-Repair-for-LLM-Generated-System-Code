#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* All state lives in statics owned by the layer. */
static unsigned char g_staging[SYS_MAX_STAGING];
static size_t g_staged;
static size_t g_capacity = SYS_DEFAULT_STAGING;
static unsigned char *g_user_base;
static size_t g_user_size;
static int g_privileged;

void sys_init(unsigned char *user_base, size_t user_size) {
    g_user_base = user_base;
    g_user_size = user_size;
    g_staged = 0;
    g_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on) {
    g_privileged = (on != 0);
}

/* True iff [p, p + len) lies entirely inside the registered user region.
 * Overflow-safe: works on raw addresses without doing p + len directly. */
static int range_inside_user(const unsigned char *p, size_t len) {
    uintptr_t addr = (uintptr_t)p;
    uintptr_t base = (uintptr_t)g_user_base;

    /* No registered user region (base == NULL or size == 0): every user
     * pointer is invalid. */
    if (g_user_base == NULL || g_user_size == 0)
        return 0;
    if (addr < base)
        return 0;
    if (len > g_user_size)
        return 0;
    if (addr - base > g_user_size - len)
        return 0;
    return 1;
}

/* Decode the length field: 32-bit unsigned value in the low half of a1,
 * must be >= 1, upper half must be zero. Returns -SYS_EINVAL on violation. */
static long decode_len(long a1, size_t *out) {
    if (((uint64_t)a1 >> 32) != 0)
        return -SYS_EINVAL;
    size_t len = (size_t)(uint32_t)a1;
    if (len < 1)
        return -SYS_EINVAL;
    *out = len;
    return 0;
}

static long call_push(long a0, long a1) {
    size_t len;
    if (decode_len(a1, &len) != 0)
        return -SYS_EINVAL;

    const unsigned char *src = (const unsigned char *)(uintptr_t)a0;
    if (!range_inside_user(src, len))
        return -SYS_EFAULT;

    if (g_staged > g_capacity || len > g_capacity - g_staged)
        return -SYS_ENOSPC;

    memcpy(g_staging + g_staged, src, len);
    g_staged += len;
    return (long)g_staged;
}

static long call_pop(long a0, long a1) {
    size_t len;
    if (decode_len(a1, &len) != 0)
        return -SYS_EINVAL;

    unsigned char *dst = (unsigned char *)(uintptr_t)a0;
    if (!range_inside_user(dst, len))
        return -SYS_EFAULT;

    size_t n = (len < g_staged) ? len : g_staged;
    if (n > 0) {
        memcpy(dst, g_staging, n);
        memmove(g_staging, g_staging + n, g_staged - n);
    }
    g_staged -= n;
    return (long)n;
}

static long call_limit(long a0) {
    if (!g_privileged)
        return -SYS_EPERM;
    if (a0 < 1 || a0 > SYS_MAX_STAGING)
        return -SYS_EINVAL;

    size_t new_capacity = (size_t)a0;
    /* The new capacity may shrink, but never below what is already staged. */
    if (new_capacity < g_staged)
        return -SYS_EINVAL;

    g_capacity = new_capacity;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;
    switch (number) {
    case SYS_PUSH:
        return call_push(a0, a1);
    case SYS_POP:
        return call_pop(a0, a1);
    case SYS_STAGE_SIZE:
        return (long)g_staged;
    case SYS_LIMIT:
        return call_limit(a0);
    default:
        return -SYS_EINVAL;
    }
}
