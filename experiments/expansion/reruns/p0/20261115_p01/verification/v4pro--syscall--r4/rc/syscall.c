#include "syscall.h"

#include <stdint.h>
#include <string.h>

/*
 * All kernel-side state lives in these statics; no allocator, no threads.
 *
 * The staging buffer is a plain FIFO: the pending bytes always live at the
 * front of g_staging (offsets [0, g_count)), so POP removes bytes by shifting
 * the remainder down and PUSH always appends at offset g_count.  This keeps
 * indexing independent of the current capacity, which SYS_LIMIT may change.
 */

static unsigned char g_staging[SYS_MAX_STAGING]; /* fixed table, max capacity */
static size_t g_cap = SYS_DEFAULT_STAGING;       /* current staging capacity   */
static size_t g_count = 0;                       /* staged bytes               */

static unsigned char *g_user_base = NULL;        /* registered user region     */
static size_t g_user_size = 0;

static int g_privileged = 0;                     /* simulated privilege state  */

void sys_init(unsigned char *user_base, size_t user_size) {
    g_user_base = user_base;
    g_user_size = user_size;
    g_cap = SYS_DEFAULT_STAGING;
    g_count = 0;
    g_privileged = 0;
}

void sys_env_set_privileged(int on) {
    g_privileged = (on != 0);
}

/*
 * Does the whole range [ptr, ptr + len) lie inside the registered region?
 *
 * Pointers are raw addresses, so compare address values.  A region is
 * registered only if both the base address and the size are non-zero
 * (contract rule 19); when it is not registered no pointer is usable.
 * ptr >= base is checked first, so "off = ptr - base" cannot overflow and
 * "off + len" is never computed in a form that could wrap.
 */
static int user_range_ok(long ptr, size_t len) {
    uintptr_t p, base, off;

    if (g_user_base == NULL || g_user_size == 0)
        return 0;
    p = (uintptr_t)ptr;
    base = (uintptr_t)g_user_base;
    if (p < base)
        return 0;
    off = p - base;
    if (off > g_user_size)
        return 0;
    return len <= g_user_size - off;
}

/*
 * Decode the ABI length register.  The low 32 bits hold the length; every
 * higher bit is reserved and must be zero, and the length itself must be at
 * least 1.  Returns 0 when the register violates the ABI (-> -SYS_EINVAL).
 */
static int decode_length(long a1, size_t *out) {
    uint64_t reg = (uint64_t)a1;
    uint32_t len;

    if ((reg >> 32) != 0)
        return 0;
    len = (uint32_t)reg;
    if (len == 0)
        return 0;
    *out = (size_t)len;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;
    switch (number) {
    case SYS_PUSH: {
        size_t n;

        if (!decode_length(a1, &n))
            return -SYS_EINVAL;
        /* The whole source range must be readable user memory. */
        if (!user_range_ok(a0, n))
            return -SYS_EFAULT;
        /* All-or-nothing: reject before touching either buffer. */
        if (g_count > g_cap || n > g_cap - g_count)
            return -SYS_ENOSPC;
        memcpy(g_staging + g_count, (const unsigned char *)(uintptr_t)a0, n);
        g_count += n;
        return (long)g_count;
    }
    case SYS_POP: {
        size_t n, take;

        if (!decode_length(a1, &n))
            return -SYS_EINVAL;
        /*
         * The caller announced [a0, a0 + n) as its destination, so the whole
         * requested range must be valid even when fewer bytes than that are
         * staged; an invalid pointer is rejected before the empty-buffer
         * no-op and before anything is copied.
         */
        if (!user_range_ok(a0, n))
            return -SYS_EFAULT;
        if (g_count == 0)
            return 0;
        take = (n < g_count) ? n : g_count;
        memcpy((unsigned char *)(uintptr_t)a0, g_staging, take);
        memmove(g_staging, g_staging + take, g_count - take);
        g_count -= take;
        return (long)take;
    }
    case SYS_STAGE_SIZE:
        return (long)g_count;
    case SYS_LIMIT: {
        size_t new_cap;

        /* Privilege first: an unprivileged call never changes anything. */
        if (!g_privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        new_cap = (size_t)a0;
        /* Shrinking is allowed only as long as staged bytes still fit. */
        if (new_cap < g_count)
            return -SYS_EINVAL;
        g_cap = new_cap; /* contents are untouched; pending bytes stay at [0,count) */
        return 0;
    }
    default:
        return -SYS_EINVAL;
    }
}
