#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* All layer state lives in these statics (fixed table + flags). */
static unsigned char staging[SYS_MAX_STAGING];
static size_t staged_size;                 /* bytes currently in the queue  */
static size_t head;                        /* FIFO head index               */
static size_t capacity = SYS_DEFAULT_STAGING;

static unsigned char *user_base;
static size_t user_size;
static int user_registered;
static int privileged;

void sys_init(unsigned char *base, size_t size)
{
    user_base = base;
    user_size = size;
    user_registered = (base != 0); /* a NULL region cannot hold anything */
    privileged = 0;
    capacity = SYS_DEFAULT_STAGING;
    staged_size = 0;
    head = 0;
    memset(staging, 0, sizeof staging);
}

void sys_env_set_privileged(int on)
{
    privileged = (on != 0);
}

/* Validate a user pointer: the whole [p, p+len) range must lie inside the
 * registered region. */
static int user_range_ok(unsigned char *p, size_t len)
{
    if (!user_registered || p == 0)
        return 0;
    if ((size_t)(p - user_base) > user_size)
        return 0;
    if (len > user_size - (size_t)(p - user_base))
        return 0;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        unsigned char *src = (unsigned char *)(uintptr_t)a0;
        /* length field: low 32 bits, at least 1, upper half zero */
        if ((unsigned long)a1 >> 32 != 0 || (unsigned long)a1 == 0)
            return -SYS_EINVAL;
        size_t len = (size_t)(unsigned long)a1 & 0xffffffffUL;
        if (!user_range_ok(src, len))
            return -SYS_EFAULT;
        if (len > capacity - staged_size)
            return -SYS_ENOSPC;
        for (size_t i = 0; i < len; i++) {
            size_t tail = (head + staged_size) % capacity;
            staging[tail] = src[i];
            staged_size++;
        }
        return (long)staged_size;
    }
    case SYS_POP: {
        unsigned char *dst = (unsigned char *)(uintptr_t)a0;
        if ((unsigned long)a1 >> 32 != 0 || (unsigned long)a1 == 0)
            return -SYS_EINVAL;
        size_t len = (size_t)(unsigned long)a1 & 0xffffffffUL;
        if (!user_range_ok(dst, len))
            return -SYS_EFAULT;
        size_t n = len < staged_size ? len : staged_size;
        for (size_t i = 0; i < n; i++) {
            dst[i] = staging[head];
            head = (head + 1) % capacity;
            staged_size--;
        }
        return (long)n;
    }
    case SYS_STAGE_SIZE:
        return (long)staged_size;
    case SYS_LIMIT:
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        /* shrink drops the tail; bytes at the head are preserved */
        capacity = (size_t)a0;
        if (staged_size > capacity) {
            staged_size = capacity;
        }
        if (head >= capacity)
            head = 0;
        return 0;
    default:
        return -SYS_EINVAL;
    }
}
