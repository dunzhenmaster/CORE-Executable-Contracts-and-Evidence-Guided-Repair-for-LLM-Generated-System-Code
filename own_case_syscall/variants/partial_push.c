/*
 * Reference implementation of syscall.h, used to calibrate the hidden suite.
 * Not given to the coding agent. Follows the contract in harness/requirements.md.
 */
#include "syscall.h"

static unsigned char *g_user_base;
static size_t g_user_size;
static int g_privileged;

static unsigned char g_staging[SYS_MAX_STAGING];
static size_t g_staged;                       /* bytes currently staged */
static size_t g_capacity = SYS_DEFAULT_STAGING;

void sys_init(unsigned char *user_base, size_t user_size) {
    g_user_base = user_base;
    g_user_size = user_size;
    g_privileged = 0;
    g_staged = 0;
    g_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on) { g_privileged = on ? 1 : 0; }

/* Is [p, p+len) inside the registered user region? */
static int user_range_ok(unsigned long p, unsigned long len) {
    unsigned long base = (unsigned long)g_user_base;
    if (g_user_base == NULL || g_user_size == 0) return 0;
    if (p < base) return 0;
    if (p - base > (unsigned long)g_user_size) return 0;
    if (len > (unsigned long)g_user_size - (p - base)) return 0;
    return 1;
}

/* Decode the 32-bit length field: reserved high bits must be zero and the length
 * must be positive. Returns 0 on success, -errno otherwise. */
static long decode_length(long a1, unsigned long *out) {
    unsigned long v = (unsigned long)a1;
    if ((v >> 32) != 0) return -SYS_EINVAL;
    if (v == 0) return -SYS_EINVAL;
    *out = v;
    return 0;
}

static long do_push(long a0, long a1) {
    unsigned long len;
    long err = decode_length(a1, &len);
    if (err != 0) return err;
    if (!user_range_ok((unsigned long)a0, len)) return -SYS_EFAULT;
    const unsigned char *src = (const unsigned char *)(unsigned long)a0;
    if (len > (unsigned long)g_capacity - (unsigned long)g_staged) {
        /* VARIANT: copies as much as fits and only then reports the failure */
        unsigned long room = (unsigned long)g_capacity - (unsigned long)g_staged;
        for (unsigned long i = 0; i < room; i++) g_staging[g_staged + i] = src[i];
        g_staged += room;
        return -SYS_ENOSPC;
    }
    for (unsigned long i = 0; i < len; i++) g_staging[g_staged + i] = src[i];
    g_staged += len;
    return (long)g_staged;
}

static long do_pop(long a0, long a1) {
    unsigned long len;
    long err = decode_length(a1, &len);
    if (err != 0) return err;
    if (!user_range_ok((unsigned long)a0, len)) return -SYS_EFAULT;
    if (g_staged == 0) return 0;         /* nothing staged: no-op success */
    unsigned long n = len < (unsigned long)g_staged ? len : (unsigned long)g_staged;
    unsigned char *dst = (unsigned char *)(unsigned long)a0;
    for (unsigned long i = 0; i < n; i++) dst[i] = g_staging[i];
    for (unsigned long i = n; i < (unsigned long)g_staged; i++) g_staging[i - n] = g_staging[i];
    g_staged -= n;
    return (long)n;
}

static long do_limit(long a0) {
    unsigned long want = (unsigned long)a0;
    if (!g_privileged) return -SYS_EPERM;
    if (want < 1 || want > (unsigned long)SYS_MAX_STAGING) return -SYS_EINVAL;
    if (want < (unsigned long)g_staged) return -SYS_EINVAL;
    g_capacity = (size_t)want;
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
