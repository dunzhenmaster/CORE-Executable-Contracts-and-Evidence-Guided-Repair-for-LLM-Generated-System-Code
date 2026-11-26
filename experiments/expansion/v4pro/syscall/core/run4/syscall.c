#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* Kernel-side staging buffer: fixed array sized for the largest allowed
 * capacity; the active capacity is tracked separately and starts at
 * SYS_DEFAULT_STAGING. */
static unsigned char staging[SYS_MAX_STAGING];
static size_t staged;
static size_t capacity = SYS_DEFAULT_STAGING;

/* Registered user region. Unregistered until sys_init registers a region
 * (base == NULL, size == 0 covers both failure modes). */
static unsigned char *user_base;
static size_t user_size;

/* Simulated ambient privilege state (environment simulation, not ABI). */
static int privileged;

void sys_init(unsigned char *base, size_t size) {
    user_base = base;
    user_size = size;
    staged = 0;
    capacity = SYS_DEFAULT_STAGING;
    privileged = 0;
}

void sys_env_set_privileged(int on) {
    privileged = on ? 1 : 0;
}

/* True only if the whole [addr, addr+len) range lies inside the registered
 * user region. Rejects NULL, out-of-region, cross-end and overflow. */
static int range_ok(long addr, size_t len) {
    uintptr_t p = (uintptr_t)addr;
    uintptr_t base = (uintptr_t)user_base;

    if (p < base) return 0;
    if ((size_t)(p - base) > user_size) return 0;
    if (user_size - (size_t)(p - base) < len) return 0;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2) {
    size_t length;
    (void)a2;

    switch (number) {
    case SYS_PUSH:
        /* Length field is a 32-bit unsigned value: upper bits must be zero,
         * length must be at least 1. */
        if (((unsigned long)a1 >> 32) != 0) return -SYS_EINVAL;
        length = (size_t)(uint32_t)(unsigned long)a1;
        if (length == 0) return -SYS_EINVAL;
        if (!range_ok(a0, length)) return -SYS_EFAULT;
        if (length > capacity - staged) return -SYS_ENOSPC;
        memcpy(staging + staged, (const void *)a0, length);
        staged += length;
        return (long)staged;

    case SYS_POP:
        if (((unsigned long)a1 >> 32) != 0) return -SYS_EINVAL;
        length = (size_t)(uint32_t)(unsigned long)a1;
        if (length == 0) return -SYS_EINVAL;
        if (!range_ok(a0, length)) return -SYS_EFAULT;
        if (staged == 0) return 0; /* no-op success, like read() on no data */
        length = length < staged ? length : staged;
        memcpy((void *)a0, staging, length);
        memmove(staging, staging + length, staged - length);
        staged -= length;
        return (long)length;

    case SYS_STAGE_SIZE:
        return (long)staged;

    case SYS_LIMIT:
        if (!privileged) return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING) return -SYS_EINVAL;
        if ((size_t)a0 < staged) return -SYS_EINVAL;
        capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
