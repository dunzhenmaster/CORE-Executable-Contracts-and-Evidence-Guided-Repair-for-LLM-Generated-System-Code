#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* All kernel-side state lives in these statics; no allocator, no threads. */

static unsigned char g_staging[SYS_MAX_STAGING]; /* fixed table, max capacity */
static unsigned char g_scratch[SYS_MAX_STAGING]; /* compaction scratch buffer  */
static size_t g_cap = SYS_DEFAULT_STAGING;       /* current staging capacity   */
static size_t g_head = 0;                        /* FIFO head offset           */
static size_t g_count = 0;                       /* staged bytes               */

static unsigned char *g_user_base = NULL;        /* registered user region     */
static size_t g_user_size = 0;

static int g_privileged = 0;                     /* simulated privilege state  */

void sys_init(unsigned char *user_base, size_t user_size) {
    g_user_base = user_base;
    g_user_size = user_size;
    g_cap = SYS_DEFAULT_STAGING;
    g_head = 0;
    g_count = 0;
    g_privileged = 0;
}

void sys_env_set_privileged(int on) {
    g_privileged = (on != 0);
}

/* Does the whole range [ptr, ptr + len) lie inside the registered region? */
static int user_range_ok(long ptr, size_t len) {
    unsigned long p = (unsigned long)ptr;
    unsigned long base = (unsigned long)(uintptr_t)g_user_base;
    if (p < base)
        return 0;
    unsigned long off = p - base;
    if (off > g_user_size)
        return 0;
    return len <= g_user_size - off;
}

/* Decode the 32-bit length register shared by SYS_PUSH and SYS_POP: the upper
 * half is reserved and must be zero, the low half must be at least 1. */
static int decode_len(long raw, size_t *out) {
    uint64_t v = (uint64_t)raw;
    if ((v >> 32) != 0 || (uint32_t)v == 0)
        return 0;
    *out = (size_t)(uint32_t)v;
    return 1;
}

/* Translate a validated user address into a host pointer. */
static unsigned char *user_ptr(long addr) {
    return g_user_base +
           ((unsigned long)addr - (unsigned long)(uintptr_t)g_user_base);
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;
    switch (number) {
    case SYS_PUSH: {
        size_t n;
        if (!decode_len(a1, &n))
            return -SYS_EINVAL;
        if (!user_range_ok(a0, n))
            return -SYS_EFAULT;
        if (n > g_cap - g_count)
            return -SYS_ENOSPC;
        const unsigned char *src = user_ptr(a0);
        for (size_t i = 0; i < n; i++)
            g_staging[(g_head + g_count + i) % g_cap] = src[i];
        g_count += n;
        return (long)g_count;
    }
    case SYS_POP: {
        size_t n;
        if (!decode_len(a1, &n))
            return -SYS_EINVAL;
        /* The whole range designated by the length field must be usable user
         * memory, even if fewer bytes end up being copied. */
        if (!user_range_ok(a0, n))
            return -SYS_EFAULT;
        size_t take = n < g_count ? n : g_count;
        if (take > 0) {
            unsigned char *dst = user_ptr(a0);
            for (size_t i = 0; i < take; i++)
                dst[i] = g_staging[(g_head + i) % g_cap];
            g_head = (g_head + take) % g_cap;
            g_count -= take;
            if (g_count == 0)
                g_head = 0;
        }
        return (long)take;
    }
    case SYS_STAGE_SIZE:
        return (long)g_count;
    case SYS_LIMIT: {
        if (!g_privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        size_t new_cap = (size_t)a0;
        /* Staged bytes must still fit in the requested capacity. */
        if (new_cap < g_count)
            return -SYS_ENOSPC;
        /* Keep the staged FIFO contents; compact them to the front so the ring
         * invariants (head < cap) hold for the new capacity. */
        for (size_t i = 0; i < g_count; i++)
            g_scratch[i] = g_staging[(g_head + i) % g_cap];
        if (g_count > 0)
            memcpy(g_staging, g_scratch, g_count);
        g_head = 0;
        g_cap = new_cap;
        return 0;
    }
    default:
        return -SYS_EINVAL;
    }
}
