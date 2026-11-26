#include "syscall.h"

#include <stdint.h>

static unsigned char staging[SYS_MAX_STAGING];
static size_t staged_len;
static size_t capacity;
static unsigned char *user_base;
static size_t user_size;
static int privileged;

void sys_init(unsigned char *base, size_t size) {
    user_base = base;
    user_size = size;
    staged_len = 0;
    capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on) {
    privileged = on ? 1 : 0;
}

static int region_valid(void) {
    return user_base != (unsigned char *)0 && user_size != 0;
}

/* Whole [ptr, ptr+len) must lie inside the registered user region. */
static int user_range_ok(long a0, uint32_t len) {
    uintptr_t p;
    uintptr_t end;

    if (!region_valid()) {
        return 0;
    }
    p = (uintptr_t)a0;
    if ((uintptr_t)len > (uintptr_t)user_size) {
        return 0;
    }
    if (p < (uintptr_t)user_base) {
        return 0;
    }
    end = p + (uintptr_t)len;
    if (end < p) {
        return 0;
    }
    if (end > (uintptr_t)user_base + (uintptr_t)user_size) {
        return 0;
    }
    return 1;
}

static int decode_length(long a1, uint32_t *out) {
    uint64_t v = (uint64_t)(unsigned long)a1;

    if ((v >> 32) != 0) {
        return 0;
    }
    *out = (uint32_t)v;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2) {
    uint32_t len;

    switch (number) {
    case SYS_PUSH:
        if (!decode_length(a1, &len) || len == 0) {
            return -SYS_EINVAL;
        }
        if (!user_range_ok(a0, len)) {
            return -SYS_EFAULT;
        }
        if ((size_t)len > capacity - staged_len) {
            return -SYS_ENOSPC;
        }
        {
            const unsigned char *src = (const unsigned char *)(uintptr_t)a0;
            size_t i;
            for (i = 0; i < (size_t)len; i++) {
                staging[staged_len + i] = src[i];
            }
            staged_len += (size_t)len;
        }
        return (long)staged_len;

    case SYS_POP:
        if (!decode_length(a1, &len) || len == 0) {
            return -SYS_EINVAL;
        }
        if (!user_range_ok(a0, len)) {
            return -SYS_EFAULT;
        }
        if (staged_len == 0) {
            return 0;
        }
        {
            size_t n = staged_len < (size_t)len ? staged_len : (size_t)len;
            unsigned char *dst = (unsigned char *)(uintptr_t)a0;
            size_t i;
            for (i = 0; i < n; i++) {
                dst[i] = staging[i];
            }
            for (i = n; i < staged_len; i++) {
                staging[i - n] = staging[i];
            }
            staged_len -= n;
            return (long)n;
        }

    case SYS_STAGE_SIZE:
        return (long)staged_len;

    case SYS_LIMIT:
        if (!privileged) {
            return -SYS_EPERM;
        }
        if (a0 < 1 || a0 > SYS_MAX_STAGING || (size_t)a0 < staged_len) {
            return -SYS_EINVAL;
        }
        capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }

    (void)a2;
}
