/*
 * syscall.c - simulated syscall layer (contract-driven implementation).
 *
 * All state lives in statics owned by the layer. No system allocator,
 * no threads, no atomics/signals/memory barriers, no file system, and no
 * memory access outside the staging buffer and the registered user region.
 */
#include "syscall.h"

#include <stdint.h>

#define SYS_LEN_MASK 0xFFFFFFFFUL /* low 32 bits of the length register */

/* The single kernel-side staging buffer, sized for the absolute maximum. */
static unsigned char staging[SYS_MAX_STAGING];

/* Registered user region (raw-address model). */
static unsigned char *user_base; /* NULL means: no region registered */
static size_t user_size;

/* Staging bookkeeping. */
static size_t staged;   /* bytes currently in the staging queue */
static size_t capacity; /* current logical capacity of the staging buffer */

/* Simulated ambient privilege state (environment emulation, not ABI). */
static int privileged;

void sys_init(unsigned char *base, size_t size)
{
    user_base = base;
    user_size = size;
    staged = 0;
    capacity = SYS_DEFAULT_STAGING;
    privileged = 0;
    for (size_t i = 0; i < SYS_MAX_STAGING; i++)
        staging[i] = 0;
}

void sys_env_set_privileged(int on)
{
    privileged = on ? 1 : 0;
}

/*
 * True iff the whole [p, p+len) interval lies inside the registered user
 * region. Overflow-safe: never computes p+len directly. An unregistered
 * region (base == NULL or size == 0) admits no user pointer.
 */
static int range_valid(const unsigned char *p, size_t len)
{
    if (user_base == NULL || user_size == 0)
        return 0;
    if (len == 0)
        return 1; /* defensive: callers enforce len >= 1 */
    uintptr_t up = (uintptr_t)p;
    uintptr_t ub = (uintptr_t)user_base;
    if (up < ub)
        return 0;
    size_t off = (size_t)(up - ub);
    if (off > user_size)
        return 0;
    return len <= user_size - off;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2; /* unused for every defined call */

    switch (number) {
    case SYS_PUSH: {
        /* Length register: upper half reserved, must be zero. */
        if (((unsigned long)a1 & ~SYS_LEN_MASK) != 0)
            return -SYS_EINVAL;
        uint32_t len = (uint32_t)((unsigned long)a1 & SYS_LEN_MASK);
        if (len == 0)
            return -SYS_EINVAL;
        const unsigned char *src =
            (const unsigned char *)(uintptr_t)(unsigned long)a0;
        if (!range_valid(src, len))
            return -SYS_EFAULT;
        if ((size_t)len > capacity - staged)
            return -SYS_ENOSPC; /* no partial copy */
        for (uint32_t i = 0; i < len; i++)
            staging[staged + i] = src[i];
        staged += len;
        return (long)staged;
    }

    case SYS_POP: {
        if (((unsigned long)a1 & ~SYS_LEN_MASK) != 0)
            return -SYS_EINVAL;
        uint32_t len = (uint32_t)((unsigned long)a1 & SYS_LEN_MASK);
        if (len == 0)
            return -SYS_EINVAL;
        unsigned char *dst =
            (unsigned char *)(uintptr_t)(unsigned long)a0;
        if (!range_valid(dst, len))
            return -SYS_EFAULT;
        if (staged == 0)
            return 0; /* like read() with no data: no-op success */
        uint32_t n = ((size_t)len < staged) ? len : (uint32_t)staged;
        for (uint32_t i = 0; i < n; i++)
            dst[i] = staging[i]; /* FIFO: earliest staged bytes first */
        for (size_t i = n; i < staged; i++)
            staging[i - n] = staging[i];
        staged -= n;
        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)staged;

    case SYS_LIMIT: {
        if (!privileged)
            return -SYS_EPERM;
        unsigned long cap = (unsigned long)a0;
        if (cap < 1 || cap > SYS_MAX_STAGING || cap < staged)
            return -SYS_EINVAL;
        capacity = (size_t)cap;
        return 0;
    }

    default:
        return -SYS_EINVAL; /* unknown call number */
    }
}
