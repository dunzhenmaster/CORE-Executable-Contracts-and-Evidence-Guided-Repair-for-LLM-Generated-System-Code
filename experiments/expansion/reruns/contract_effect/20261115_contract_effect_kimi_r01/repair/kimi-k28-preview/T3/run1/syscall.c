#include "syscall.h"

#include <stdint.h>
#include <string.h>

/*
 * Simulated syscall layer.
 *
 * All state lives in statics below. The staging buffer is a FIFO byte queue
 * addressed by a head index plus a count; PUSH appends at the tail, POP takes
 * from the head.
 */

static unsigned char staging[SYS_MAX_STAGING];
static size_t staging_head;   /* index of oldest staged byte            */
static size_t staged_count;   /* number of bytes currently staged       */
static size_t staging_cap;    /* current capacity (<= SYS_MAX_STAGING)  */

static unsigned char *user_base;
static size_t user_size;
static int env_privileged;

void sys_init(unsigned char *base, size_t size)
{
    user_base = base;
    user_size = size;
    staging_head = 0;
    staged_count = 0;
    staging_cap = SYS_DEFAULT_STAGING;
    /* The privilege bit is environment state; the contract leaves whether
     * sys_init resets it unspecified, so it is left untouched. */
}

void sys_env_set_privileged(int on)
{
    env_privileged = (on != 0);
}

/* Whole [ptr, ptr+len) must lie inside the registered user region. */
static int user_range_ok(uintptr_t ptr, uint32_t len)
{
    uintptr_t base = (uintptr_t)user_base;

    if (user_base == NULL || user_size == 0)
        return 0;
    if (ptr < base)
        return 0;
    /* ptr - base cannot wrap: ptr >= base here. */
    if ((size_t)(ptr - base) > user_size)
        return 0;
    return len <= user_size - (size_t)(ptr - base);
}

/* Validate the PUSH/POP length register: low 32 bits, >= 1. */
static int length_field_ok(long a1, uint32_t *out)
{
    uint64_t raw = (uint64_t)(unsigned long)a1;

    if ((raw >> 32) != 0)
        return 0;
    if (raw == 0)
        return 0;
    *out = (uint32_t)raw;
    return 1;
}

static long sys_push(long a0, long a1)
{
    uint32_t len;
    uintptr_t ptr = (uintptr_t)(unsigned long)a0;

    if (!length_field_ok(a1, &len))
        return -SYS_EINVAL;
    if (!user_range_ok(ptr, len))
        return -SYS_EFAULT;
    if (len > staging_cap - staged_count)
        return -SYS_ENOSPC;

    {
        size_t tail = (staging_head + staged_count) % staging_cap;
        size_t first = staging_cap - tail;

        if (first > len)
            first = len;
        memcpy(staging + tail, (const void *)ptr, first);
        memcpy(staging, (const void *)(ptr + first), len - first);
    }
    staged_count += len;
    return (long)staged_count;
}

static long sys_pop(long a0, long a1)
{
    uint32_t len;
    uintptr_t ptr = (uintptr_t)(unsigned long)a0;
    size_t n;

    if (!length_field_ok(a1, &len))
        return -SYS_EINVAL;
    if (!user_range_ok(ptr, len))
        return -SYS_EFAULT;
    if (staged_count == 0)
        return 0;

    n = staged_count < (size_t)len ? staged_count : (size_t)len;
    {
        size_t first = staging_cap - staging_head;

        if (first > n)
            first = n;
        memcpy((void *)ptr, staging + staging_head, first);
        memcpy((void *)(ptr + first), staging, n - first);
    }
    staging_head = (staging_head + n) % staging_cap;
    staged_count -= n;
    if (staged_count == 0)
        staging_head = 0;
    return (long)n;
}

static long sys_limit(long a0)
{
    long new_cap = a0;

    if (!env_privileged)
        return -SYS_EPERM;
    if (new_cap < 1 || new_cap > SYS_MAX_STAGING ||
        (size_t)new_cap < staged_count)
        return -SYS_EINVAL;

    /*
     * The staging buffer is addressed as a ring of staging_cap bytes, so the
     * queued bytes were placed on ring boundaries of the OLD capacity.  If the
     * capacity changes, those physical placements are no longer consistent
     * with head/count addressing under the new capacity, which corrupts the
     * FIFO content seen by later PUSH/POP.  Re-linearize the queue at offset 0
     * (FIFO order and staged byte count unchanged) before switching capacity.
     * A scratch buffer is required: the wrap segment [0, head+count-cap) would
     * otherwise be overwritten by the first move before it is copied out.
     */
    if (staged_count > 0 && staging_head != 0) {
        unsigned char scratch[SYS_MAX_STAGING];
        size_t first = staging_cap - staging_head;

        if (first > staged_count)
            first = staged_count;
        memcpy(scratch, staging + staging_head, first);
        memcpy(scratch + first, staging, staged_count - first);
        memcpy(staging, scratch, staged_count);
        staging_head = 0;
    }
    staging_cap = (size_t)new_cap;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH:
        return sys_push(a0, a1);
    case SYS_POP:
        return sys_pop(a0, a1);
    case SYS_STAGE_SIZE:
        return (long)staged_count;
    case SYS_LIMIT:
        return sys_limit(a0);
    default:
        return -SYS_EINVAL;
    }
}
