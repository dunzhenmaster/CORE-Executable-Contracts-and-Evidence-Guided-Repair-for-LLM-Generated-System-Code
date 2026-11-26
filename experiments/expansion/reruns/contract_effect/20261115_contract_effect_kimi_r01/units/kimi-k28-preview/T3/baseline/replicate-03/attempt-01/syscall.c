#include "syscall.h"

#include <stdint.h>

/* Kernel-side state owned by the layer. */
static unsigned char staging_buf[SYS_MAX_STAGING];
static size_t staging_head;   /* bytes removed from the front */
static size_t staged_count;   /* total bytes ever appended        */
static int initialized;
static int privileged;

static unsigned char *user_base;
static size_t user_size;

void sys_init(unsigned char *base, size_t size)
{
    user_base = base;
    user_size = size;
    staging_head = 0;
    staged_count = 0;
    initialized = 1;
    privileged = 0;
}

void sys_env_set_privileged(int on)
{
    privileged = on ? 1 : 0;
}

/* Return 1 when [addr, addr+len) lies entirely inside the user region. */
static int user_range_ok(unsigned long addr, unsigned long len)
{
    unsigned long base;

    if (!initialized || user_size == 0)
        return 0;
    base = (unsigned long)(uintptr_t)user_base;
    if (addr < base)
        return 0;
    if (len > user_size)
        return 0;
    if (addr - base > user_size - len)
        return 0;
    return 1;
}

static long sys_push(long a0, long a1)
{
    unsigned long addr = (unsigned long)a0;
    unsigned long len;
    size_t tail;

    /* length field: low 32 bits, at least 1, upper half zero */
    if ((unsigned long)a1 >> 32)
        return -SYS_EINVAL;
    len = (unsigned long)a1 & 0xfffffffful;
    if (len < 1)
        return -SYS_EINVAL;
    if (!user_range_ok(addr, len))
        return -SYS_EFAULT;

    tail = staged_count - staging_head;
    if (len > SYS_MAX_STAGING - tail)
        return -SYS_ENOSPC;

    for (unsigned long i = 0; i < len; i++)
        staging_buf[(staging_head + tail + i) % SYS_MAX_STAGING]
            = ((const unsigned char *)(uintptr_t)addr)[i];
    staged_count += len;
    return (long)(staged_count - staging_head);
}

static long sys_pop(long a0, long a1)
{
    unsigned long addr = (unsigned long)a0;
    unsigned long len;
    size_t avail;

    if ((unsigned long)a1 >> 32)
        return -SYS_EINVAL;
    len = (unsigned long)a1 & 0xfffffffful;
    if (len < 1)
        return -SYS_EINVAL;
    if (!user_range_ok(addr, len))
        return -SYS_EFAULT;

    avail = staged_count - staging_head;
    if (len > avail)
        len = avail;

    for (unsigned long i = 0; i < len; i++)
        ((unsigned char *)(uintptr_t)addr)[i]
            = staging_buf[(staging_head + i) % SYS_MAX_STAGING];
    staging_head += (size_t)len;
    if (staging_head == staged_count) {
        /* queue drained: fold the offsets back to zero */
        staging_head = 0;
        staged_count = 0;
    }
    return (long)len;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    if (!initialized)
        return -SYS_EINVAL;

    switch (number) {
    case SYS_PUSH:
        return sys_push(a0, a1);
    case SYS_POP:
        return sys_pop(a0, a1);
    case SYS_STAGE_SIZE:
        return (long)(staged_count - staging_head);
    case SYS_LIMIT: {
        unsigned long cap = (unsigned long)a0;

        if (!privileged)
            return -SYS_EPERM;
        if (cap < 1 || cap > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        /* Shrink the logical queue to the new capacity, dropping
         * the oldest bytes if the new capacity is smaller than the
         * current occupancy. */
        size_t occ = staged_count - staging_head;
        if (occ > cap) {
            staging_head += occ - cap;
            occ = cap;
        }
        if (staging_head == staged_count) {
            staging_head = 0;
            staged_count = 0;
        }
        return 0;
    }
    default:
        return -SYS_EINVAL;
    }
}
