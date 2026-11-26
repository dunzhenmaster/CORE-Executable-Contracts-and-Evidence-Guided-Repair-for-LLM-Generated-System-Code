#include "syscall.h"

#include <stdint.h>
#include <string.h>

/*
 * Simulated syscall layer. All kernel-side state lives in this translation
 * unit's statics: no allocator, no threads, no access outside the staging
 * buffer and the registered user region.
 */

/* One fixed staging buffer; the active capacity (g_capacity) is always <= its
 * size and always >= the number of currently staged bytes. */
static unsigned char g_staging[SYS_MAX_STAGING];

/* Registered user region: [g_base, g_base + g_size). NULL/0 means no region. */
static unsigned char *g_base;
static size_t g_size;

/* Bytes currently held in the staging queue, kept at indices [0, g_staged). */
static size_t g_staged;

/* Active staging capacity (SYS_DEFAULT_STAGING after sys_init). */
static size_t g_capacity;

/* Simulated ambient privilege bit (environment only, not part of the ABI). */
static int g_privileged;

void sys_init(unsigned char *user_base, size_t user_size) {
    g_base = user_base;
    g_size = user_size;
    g_staged = 0;
    g_capacity = SYS_DEFAULT_STAGING;
    /* Resetting the privilege bit is deliberately unspecified by the
     * contract; tests always set it explicitly, so leave it untouched. */
}

void sys_env_set_privileged(int on) {
    g_privileged = on ? 1 : 0;
}

/* Validate the 32-bit length register: reserved upper half must be clear and
 * the value must be at least 1. Returns 0 (and leaves *out untouched) on
 * failure. */
static int valid_length(long reg, uint32_t *out) {
    uint64_t raw = (uint64_t)reg;
    if (raw > 0xffffffffULL) {
        return 0;
    }
    uint32_t len = (uint32_t)raw;
    if (len == 0U) {
        return 0;
    }
    *out = len;
    return 1;
}

/* True only when the whole [ptr, ptr + len) range lies inside the registered
 * user region. All arithmetic is overflow-free: once ptr >= base, offsets are
 * bounded by the region size, and a wrapping ptr+len (ptr beyond the region
 * end) fails the offset/size comparisons. An unregistered region rejects
 * everything. */
static int range_in_region(uintptr_t ptr, size_t len) {
    if (g_base == NULL || g_size == 0U) {
        return 0;
    }
    uintptr_t base = (uintptr_t)g_base;
    if (ptr < base) {
        return 0;
    }
    uintptr_t off = ptr - base;
    if (off > g_size) {
        return 0;
    }
    if (len > g_size - (size_t)off) {
        return 0;
    }
    return 1;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2; /* no defined call uses a2 */

    switch (number) {
    case SYS_PUSH: {
        uint32_t len;
        if (!valid_length(a1, &len)) {
            return -SYS_EINVAL;
        }
        uintptr_t ptr = (uintptr_t)a0;
        if (!range_in_region(ptr, (size_t)len)) {
            return -SYS_EFAULT;
        }
        /* Invariant: g_staged <= g_capacity, so this cannot underflow.
         * Check space before touching anything: no partial copies. */
        if ((size_t)len > g_capacity - g_staged) {
            return -SYS_ENOSPC;
        }
        memcpy(g_staging + g_staged, (const void *)ptr, (size_t)len);
        g_staged += (size_t)len;
        return (long)g_staged;
    }

    case SYS_POP: {
        uint32_t len;
        if (!valid_length(a1, &len)) {
            return -SYS_EINVAL;
        }
        uintptr_t ptr = (uintptr_t)a0;
        if (!range_in_region(ptr, (size_t)len)) {
            return -SYS_EFAULT;
        }
        /* Empty queue: no-op success, mirroring read() with no data. */
        if (g_staged == 0U) {
            return 0;
        }
        size_t n = (size_t)len;
        if (n > g_staged) {
            n = g_staged;
        }
        /* FIFO: take from the head, then shift the remainder forward. */
        memcpy((void *)ptr, g_staging, n);
        size_t remain = g_staged - n;
        if (remain != 0U) {
            memmove(g_staging, g_staging + n, remain);
        }
        g_staged = remain;
        return (long)n;
    }

    case SYS_STAGE_SIZE:
        /* Arguments are ignored by definition. */
        return (long)g_staged;

    case SYS_LIMIT: {
        if (!g_privileged) {
            return -SYS_EPERM;
        }
        long new_cap = a0;
        if (new_cap < 1L || new_cap > (long)SYS_MAX_STAGING) {
            return -SYS_EINVAL;
        }
        if ((size_t)new_cap < g_staged) {
            return -SYS_EINVAL;
        }
        g_capacity = (size_t)new_cap;
        return 0;
    }

    default:
        return -SYS_EINVAL;
    }
}
