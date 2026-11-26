#include "syscall.h"

#include <string.h>

/*
 * Simulated syscall layer.
 *
 * Kernel-side state, all owned by this module as statics:
 *   - one staging buffer of at most SYS_MAX_STAGING bytes, used as a FIFO
 *     byte queue (head at index 0, tail at index stage_count - 1);
 *   - the registered user address space [user_base, user_base + user_size);
 *   - the current staging capacity (SYS_DEFAULT_STAGING until SYS_LIMIT);
 *   - the ambient privilege flag.
 *
 * No system allocator, no threads, no signals: the queue is kept compacted
 * at the front of the fixed buffer, so POP moves the remainder down.
 */

static unsigned char stage[SYS_MAX_STAGING];
static size_t stage_count;      /* bytes currently queued               */
static size_t stage_capacity;   /* current staging capacity             */

static unsigned char *user_base;
static size_t user_size;

static int privileged;

void sys_init(unsigned char *base, size_t size) {
    user_base = base;
    user_size = size;
    stage_count = 0;
    stage_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on) {
    privileged = (on != 0);
}

/* True if [addr, addr + len) lies entirely inside the registered region. */
static int user_range_ok(unsigned long addr, unsigned long len) {
    unsigned long base = (unsigned long)user_base;
    unsigned long size = (unsigned long)user_size;
    unsigned long off;

    if (addr < base)
        return 0;
    off = addr - base;
    if (off > size)
        return 0;
    if (len > size - off)
        return 0;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;

    switch (number) {
    case SYS_PUSH:
    case SYS_POP: {
        unsigned long lenreg = (unsigned long)a1;
        unsigned long len;
        unsigned long off;

        /* The length field is a 32-bit value in the low half of the
         * register; the upper half is reserved and must be zero, and the
         * length must be at least 1. */
        if ((lenreg >> 32) != 0)
            return -SYS_EINVAL;
        len = lenreg & 0xFFFFFFFFUL;
        if (len == 0)
            return -SYS_EINVAL;

        /* The whole range the pointer designates must be usable. */
        if (!user_range_ok((unsigned long)a0, len))
            return -SYS_EFAULT;

        off = (unsigned long)a0 - (unsigned long)user_base;

        if (number == SYS_PUSH) {
            if (stage_count + len > stage_capacity)
                return -SYS_ENOSPC;
            memcpy(stage + stage_count, user_base + off, len);
            stage_count += len;
            return (long)stage_count;
        } else {
            unsigned long n = (len < (unsigned long)stage_count)
                                  ? len
                                  : (unsigned long)stage_count;
            memcpy(user_base + off, stage, n);
            memmove(stage, stage + n, stage_count - (size_t)n);
            stage_count -= (size_t)n;
            return (long)n;
        }
    }

    case SYS_STAGE_SIZE:
        return (long)stage_count;

    case SYS_LIMIT:
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        stage_capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
