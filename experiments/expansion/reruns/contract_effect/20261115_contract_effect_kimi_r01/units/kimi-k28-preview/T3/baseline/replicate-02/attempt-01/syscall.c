#include "syscall.h"

#include <stdint.h>

/*
 * Simulated syscall layer (see syscall.h for the model and ABI).
 *
 * All state lives in statics owned by this module. No allocator, no threads,
 * no signals/atomics, no filesystem access.
 */

static unsigned char *g_user_base;
static size_t         g_user_size;

static unsigned char  g_stage[SYS_MAX_STAGING];
static size_t         g_stage_cap;   /* current staging capacity          */
static size_t         g_stage_len;   /* bytes currently staged            */
static size_t         g_stage_off;   /* head offset into the byte queue   */

static int            g_privileged;  /* simulated ambient privilege state */

void sys_init(unsigned char *user_base, size_t user_size) {
    g_user_base   = user_base;
    g_user_size   = user_size;
    g_stage_cap   = SYS_DEFAULT_STAGING;
    g_stage_len   = 0;
    g_stage_off   = 0;
    g_privileged  = 0;
}

void sys_env_set_privileged(int on) {
    g_privileged = (on != 0) ? 1 : 0;
}

/* Whole-range check: [p, p + n) must lie inside the registered region. */
static int user_range_ok(const unsigned char *p, uint32_t n) {
    size_t off;
    size_t base;

    if (g_user_base == 0) {
        return 0;
    }
    if (n == 0) {
        return 0; /* length is at least 1 per ABI, so 0 is invalid anyway */
    }
    base = (size_t)(uintptr_t)g_user_base;
    if ((size_t)(uintptr_t)p < base) {
        return 0;
    }
    off = (size_t)(uintptr_t)p - base;
    if (off > g_user_size) {
        return 0;
    }
    if ((size_t)n > g_user_size - off) {
        return 0;
    }
    return 1;
}

static long sys_push(long a0, long a1) {
    const unsigned char *src = (const unsigned char *)(uintptr_t)a0;
    uint32_t n = (uint32_t)((unsigned long)a1 & 0xffffffffu);

    if ((unsigned long)a1 >> 32 != 0) {
        return -SYS_EINVAL; /* upper half of length register must be zero */
    }
    if (n < 1) {
        return -SYS_EINVAL;
    }
    if (!user_range_ok(src, n)) {
        return -SYS_EFAULT;
    }
    if (n > g_stage_cap - g_stage_len) {
        return -SYS_ENOSPC;
    }
    {
        size_t i;
        size_t tail = (g_stage_off + g_stage_len) % g_stage_cap;
        for (i = 0; i < n; i++) {
            g_stage[tail] = src[i];
            tail = (tail + 1) % g_stage_cap;
        }
        g_stage_len += n;
    }
    return (long)g_stage_len;
}

static long sys_pop(long a0, long a1) {
    unsigned char *dst = (unsigned char *)(uintptr_t)a0;
    uint32_t n = (uint32_t)((unsigned long)a1 & 0xffffffffu);
    size_t to_copy;

    if ((unsigned long)a1 >> 32 != 0) {
        return -SYS_EINVAL;
    }
    if (n < 1) {
        return -SYS_EINVAL;
    }
    if (!user_range_ok(dst, n)) {
        return -SYS_EFAULT;
    }
    to_copy = (n < g_stage_len) ? (size_t)n : g_stage_len;
    {
        size_t i;
        for (i = 0; i < to_copy; i++) {
            dst[i] = g_stage[g_stage_off];
            g_stage_off = (g_stage_off + 1) % g_stage_cap;
        }
        g_stage_len -= to_copy;
        if (g_stage_len == 0) {
            g_stage_off = 0;
        }
    }
    return (long)to_copy;
}

static long sys_limit(long a0) {
    unsigned long v = (unsigned long)a0;

    if (!g_privileged) {
        return -SYS_EPERM;
    }
    if (v < 1 || v > SYS_MAX_STAGING) {
        return -SYS_EINVAL;
    }
    /* Shrinking below the currently staged bytes is not allowed. */
    if (v < g_stage_len) {
        return -SYS_ENOSPC;
    }
    g_stage_cap = (size_t)v;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;
    switch (number) {
    case SYS_PUSH:
        return sys_push(a0, a1);
    case SYS_POP:
        return sys_pop(a0, a1);
    case SYS_STAGE_SIZE:
        return (long)g_stage_len;
    case SYS_LIMIT:
        return sys_limit(a0);
    default:
        return -SYS_EINVAL;
    }
}
