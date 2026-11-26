#include "syscall.h"

#include <stdint.h>

/*
 * Simulated syscall layer.
 *
 * All state is module-owned. The staging area is a FIFO byte queue kept
 * normalized at the front of the static buffer: staging[0] is always the head,
 * so shrinking the staging capacity at any time never invalidates the queue.
 */

static unsigned char staging[SYS_MAX_STAGING];

static unsigned char *region_base;
static size_t region_size;
static size_t staged_count;
static size_t staged_capacity;
static int privileged;

static void copy_bytes(unsigned char *dst, const unsigned char *src, size_t n) {
    size_t i;

    for (i = 0; i < n; i++) {
        dst[i] = src[i];
    }
}

/*
 * A raw address designates a usable user pointer only if the whole range
 * [addr, addr + len) lies inside the registered region.  The subtraction form
 * avoids pointer/integer overflow.
 */
static int user_range_ok(uintptr_t addr, unsigned int len) {
    uintptr_t base = (uintptr_t)region_base;
    uintptr_t end;
    size_t size = region_size;

    /*
     * An unregistered region (NULL base or zero size) makes every user pointer
     * unusable; in particular a NULL base must not turn [0, size) into a
     * seemingly valid user range.
     */
    if (region_base == NULL || size == 0) {
        return 0;
    }
    if (size > (size_t)(UINTPTR_MAX - base)) {
        /* The registered region wraps around the address space. */
        return 0;
    }
    end = base + size;

    if (addr < base || addr > end) {
        return 0;
    }
    return (uintptr_t)len <= end - addr;
}

/*
 * Decode the ABI length word: the low 32 bits hold the length, the upper half
 * is reserved and must be zero.  The length itself must be at least 1.
 */
static int decode_length(long a1, unsigned int *out) {
    unsigned long long raw = (unsigned long long)a1;

    if ((raw >> 32) != 0) {
        return 0;
    }
    if ((raw & 0xffffffffULL) == 0) {
        return 0;
    }
    *out = (unsigned int)(raw & 0xffffffffULL);
    return 1;
}

void sys_init(unsigned char *user_base, size_t user_size) {
    region_base = user_base;
    region_size = user_size;
    staged_count = 0;
    staged_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on) {
    privileged = (on != 0);
}

long sys_call(long number, long a0, long a1, long a2) {
    unsigned int len;
    uintptr_t addr;

    (void)a2;

    switch (number) {
    case SYS_PUSH:
    case SYS_POP:
        if (!decode_length(a1, &len)) {
            return -SYS_EINVAL;
        }
        addr = (uintptr_t)a0;
        if (!user_range_ok(addr, len)) {
            return -SYS_EFAULT;
        }

        if (number == SYS_PUSH) {
            if ((unsigned long long)staged_count + (unsigned long long)len >
                (unsigned long long)staged_capacity) {
                return -SYS_ENOSPC;
            }
            copy_bytes(staging + staged_count,
                       (const unsigned char *)addr, (size_t)len);
            staged_count += (size_t)len;
            return (long)staged_count;
        } else {
            size_t n = staged_count < (size_t)len ? staged_count : (size_t)len;
            size_t i;

            copy_bytes((unsigned char *)addr, staging, n);
            for (i = 0; i + n < staged_count; i++) {
                staging[i] = staging[i + n];
            }
            staged_count -= n;
            return (long)n;
        }

    case SYS_STAGE_SIZE:
        return (long)staged_count;

    case SYS_LIMIT:
        if (!privileged) {
            return -SYS_EPERM;
        }
        /*
         * The new capacity must stay within [1, SYS_MAX_STAGING] and may never
         * drop below the bytes already staged; on rejection nothing changes.
         */
        if (a0 < 1 || a0 > (long)SYS_MAX_STAGING ||
            (size_t)a0 < staged_count) {
            return -SYS_EINVAL;
        }
        staged_capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
