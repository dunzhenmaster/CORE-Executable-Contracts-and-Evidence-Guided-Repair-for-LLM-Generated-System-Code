#include "syscall.h"

#include <stdint.h>
#include <string.h>

static unsigned char g_staging[SYS_MAX_STAGING];
static unsigned char g_scratch[SYS_MAX_STAGING];

static unsigned char *g_user_base;
static size_t g_user_size;
static int g_region_registered;

static size_t g_head;   /* index of oldest staged byte */
static size_t g_size;   /* number of staged bytes */
static size_t g_capacity = SYS_DEFAULT_STAGING;

static int g_privileged;

void sys_init(unsigned char *user_base, size_t user_size) {
    g_user_base = user_base;
    g_user_size = user_size;
    g_region_registered = (user_base != 0) && (user_size != 0);
    g_head = 0;
    g_size = 0;
    g_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on) {
    g_privileged = (on != 0);
}

/* Check that [ptr, ptr+len) lies entirely inside the registered user
 * region. Uses offset arithmetic so pointer overflow cannot slip through. */
static int user_range_ok(uintptr_t ptr, size_t len) {
    uintptr_t base;
    uintptr_t off;

    if (!g_region_registered) {
        return 0;
    }
    base = (uintptr_t)g_user_base;
    if (ptr < base) {
        return 0;
    }
    off = ptr - base;
    if (off > (uintptr_t)g_user_size) {
        return 0;
    }
    if (len > (size_t)((uintptr_t)g_user_size - off)) {
        return 0;
    }
    return 1;
}

/* Validate the length register: upper 32 bits must be zero and the
 * low 32 bits must be at least 1. */
static int length_ok(long a1, size_t *out) {
    uint64_t v = (uint64_t)(unsigned long)a1;

    if ((v >> 32) != 0) {
        return 0;
    }
    if ((uint32_t)v == 0) {
        return 0;
    }
    *out = (size_t)(uint32_t)v;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        size_t len;
        size_t i;

        if (!length_ok(a1, &len)) {
            return -SYS_EINVAL;
        }
        if (!user_range_ok((uintptr_t)(unsigned long)a0, len)) {
            return -SYS_EFAULT;
        }
        if (len > g_capacity - g_size) {
            return -SYS_ENOSPC; /* no partial copy: state untouched */
        }
        for (i = 0; i < len; i++) {
            size_t idx = g_head + g_size;
            if (idx >= g_capacity) {
                idx -= g_capacity;
            }
            g_staging[idx] = ((unsigned char *)(uintptr_t)(unsigned long)a0)[i];
            g_size++;
        }
        return (long)g_size;
    }
    case SYS_POP: {
        size_t len;
        size_t n;
        size_t i;

        if (!length_ok(a1, &len)) {
            return -SYS_EINVAL;
        }
        if (!user_range_ok((uintptr_t)(unsigned long)a0, len)) {
            return -SYS_EFAULT;
        }
        if (g_size == 0) {
            return 0; /* nothing staged: no-op success */
        }
        n = (len < g_size) ? len : g_size;
        for (i = 0; i < n; i++) {
            size_t idx = g_head + i;
            if (idx >= g_capacity) {
                idx -= g_capacity;
            }
            ((unsigned char *)(uintptr_t)(unsigned long)a0)[i] = g_staging[idx];
        }
        g_head = (g_head + n) % g_capacity;
        g_size -= n;
        if (g_size == 0) {
            g_head = 0;
        }
        return (long)n;
    }
    case SYS_STAGE_SIZE:
        return (long)g_size;
    case SYS_LIMIT: {
        long new_cap = a0;

        if (!g_privileged) {
            return -SYS_EPERM; /* state unchanged */
        }
        if (new_cap < 1 || new_cap > (long)SYS_MAX_STAGING ||
            (size_t)new_cap < g_size) {
            return -SYS_EINVAL; /* state unchanged */
        }
        /* Compact the queue to the front so the circular indices stay
         * valid for the new capacity (g_head may be >= new_cap after a
         * shrink). The wrap arithmetic in PUSH/POP subtracts g_capacity
         * only once, which is correct only while g_head < g_capacity. */
        if (g_size > 0 && g_head != 0) {
            size_t first = g_capacity - g_head;
            if (g_size <= first) {
                memmove(g_staging, g_staging + g_head, g_size);
            } else {
                /* The queue wraps the old capacity; rotate it to the
                 * front. Park the wrapped tail (indices [0, g_size-first))
                 * in a scratch area first, since there is no spare room
                 * inside the buffer when g_size is close to g_capacity. */
                size_t wrapped = g_size - first;
                memmove(g_scratch, g_staging, wrapped);
                memmove(g_staging, g_staging + g_head, first);
                memmove(g_staging + first, g_scratch, wrapped);
                memset(g_scratch, 0, wrapped);
            }
            g_head = 0;
        }
        g_capacity = (size_t)new_cap;
        return 0;
    }
    default:
        return -SYS_EINVAL;
    }
}
