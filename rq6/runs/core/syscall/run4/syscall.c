#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* Kernel-side state: all static, no allocator, no threads. */
static unsigned char staging[SYS_MAX_STAGING];
static size_t staged;        /* bytes currently in the staging queue      */
static size_t capacity;      /* current staging capacity                  */
static unsigned char *user_base;
static size_t user_size;
static int privileged;

/* Validate the length field: a 32-bit unsigned value in the low half of a
 * 64-bit register, with all upper bits zero, and at least 1. */
static int length_field_ok(long a1) {
    unsigned long long u = (unsigned long long)a1;
    if (u == 0ULL || u > 0xFFFFFFFFULL) {
        return 0;
    }
    return 1;
}

/* True iff [ptr, ptr+len) lies entirely inside the registered user region. */
static int user_range_ok(unsigned long long ptr, unsigned long long len) {
    unsigned long long base;
    unsigned long long off;

    if (user_base == NULL || user_size == 0) {
        return 0;
    }
    base = (unsigned long long)(uintptr_t)user_base;
    if (ptr < base) {
        return 0;
    }
    off = ptr - base;
    if (off > (unsigned long long)user_size) {
        return 0;
    }
    if (len > (unsigned long long)user_size - off) {
        return 0;
    }
    return 1;
}

void sys_init(unsigned char *base, size_t size) {
    if (base == NULL || size == 0) {
        user_base = NULL;
        user_size = 0;
    } else {
        user_base = base;
        user_size = size;
    }
    staged = 0;
    capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on) {
    privileged = on ? 1 : 0;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        unsigned long long len = (unsigned long long)a1;
        unsigned long long ptr = (unsigned long long)a0;

        if (!length_field_ok(a1)) {
            return -SYS_EINVAL;
        }
        if (!user_range_ok(ptr, len)) {
            return -SYS_EFAULT;
        }
        if (len > (unsigned long long)(capacity - staged)) {
            return -SYS_ENOSPC;
        }
        memcpy(staging + staged, (const void *)(uintptr_t)ptr, (size_t)len);
        staged += (size_t)len;
        return (long)staged;
    }

    case SYS_POP: {
        unsigned long long len = (unsigned long long)a1;
        unsigned long long ptr = (unsigned long long)a0;
        size_t n;

        if (!length_field_ok(a1)) {
            return -SYS_EINVAL;
        }
        if (!user_range_ok(ptr, len)) {
            return -SYS_EFAULT;
        }
        if (staged == 0) {
            return 0;
        }
        n = ((size_t)len < staged) ? (size_t)len : staged;
        memcpy((void *)(uintptr_t)ptr, staging, n);
        if (n < staged) {
            memmove(staging, staging + n, staged - n);
        }
        staged -= n;
        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)staged;

    case SYS_LIMIT: {
        unsigned long long newcap = (unsigned long long)a0;

        if (!privileged) {
            return -SYS_EPERM;
        }
        if (newcap == 0ULL || newcap > (unsigned long long)SYS_MAX_STAGING) {
            return -SYS_EINVAL;
        }
        if (newcap < (unsigned long long)staged) {
            return -SYS_EINVAL;
        }
        capacity = (size_t)newcap;
        return 0;
    }

    default:
        return -SYS_EINVAL;
    }
}
