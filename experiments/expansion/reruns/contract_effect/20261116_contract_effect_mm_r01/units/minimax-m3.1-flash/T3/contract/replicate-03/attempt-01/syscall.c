#include <stdint.h>
#include <string.h>

#include "syscall.h"

static unsigned char staging[SYS_MAX_STAGING];
static size_t staged_bytes;
static size_t staging_capacity = SYS_DEFAULT_STAGING;

static unsigned char *user_base;
static size_t user_size;

static int privileged;

void sys_init(unsigned char *base, size_t size)
{
    if (base == NULL || size == 0) {
        user_base = NULL;
        user_size = 0;
    } else {
        user_base = base;
        user_size = size;
    }
    staged_bytes = 0;
    staging_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    privileged = on ? 1 : 0;
}

static int decode_length(long raw, uint32_t *out)
{
    uint64_t u = (uint64_t)raw;

    if ((u >> 32) != 0) {
        return -1;
    }
    if ((uint32_t)u == 0) {
        return -1;
    }
    *out = (uint32_t)u;
    return 0;
}

static int user_range_ok(uintptr_t ptr, size_t len)
{
    uintptr_t base;

    if (user_base == NULL || user_size == 0) {
        return 0;
    }
    base = (uintptr_t)user_base;
    if (ptr < base) {
        return 0;
    }
    {
        size_t off = (size_t)(ptr - base);
        if (off > user_size) {
            return 0;
        }
        if (len > user_size - off) {
            return 0;
        }
    }
    return 1;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        uint32_t len;
        uintptr_t ptr;

        if (decode_length(a1, &len) != 0) {
            return -SYS_EINVAL;
        }
        ptr = (uintptr_t)a0;
        if (!user_range_ok(ptr, len)) {
            return -SYS_EFAULT;
        }
        if ((size_t)len > staging_capacity - staged_bytes) {
            return -SYS_ENOSPC;
        }
        memcpy(staging + staged_bytes, (const void *)ptr, len);
        staged_bytes += len;
        return (long)staged_bytes;
    }

    case SYS_POP: {
        uint32_t len;
        uintptr_t ptr;
        size_t n;

        if (decode_length(a1, &len) != 0) {
            return -SYS_EINVAL;
        }
        ptr = (uintptr_t)a0;
        if (!user_range_ok(ptr, len)) {
            return -SYS_EFAULT;
        }
        if (staged_bytes == 0) {
            return 0;
        }
        n = ((size_t)len < staged_bytes) ? (size_t)len : staged_bytes;
        memcpy((void *)ptr, staging, n);
        staged_bytes -= n;
        if (staged_bytes > 0) {
            memmove(staging, staging + n, staged_bytes);
        }
        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)staged_bytes;

    case SYS_LIMIT: {
        long cap = a0;

        if (!privileged) {
            return -SYS_EPERM;
        }
        if (cap < 1 || cap > (long)SYS_MAX_STAGING) {
            return -SYS_EINVAL;
        }
        if ((size_t)cap < staged_bytes) {
            return -SYS_EINVAL;
        }
        staging_capacity = (size_t)cap;
        return 0;
    }

    default:
        return -SYS_EINVAL;
    }
}
