#include "syscall.h"

#include <stdint.h>

/*
 * All state lives in statics owned by this layer. The staging buffer is a
 * byte queue: bytes are appended at the tail (head + size, modulo capacity)
 * and removed from the head.
 */
static unsigned char staging[SYS_MAX_STAGING];

static unsigned char *user_base;      /* registered user region, or NULL   */
static size_t user_size;              /* length of the registered region   */
static int region_registered;         /* set by sys_init()                 */
static int privileged;                /* ambient privilege state           */
static size_t capacity;               /* current staging capacity          */
static size_t head;                   /* index of the oldest queued byte   */
static size_t size;                   /* number of queued bytes            */

void sys_init(unsigned char *base, size_t len)
{
    user_base = base;
    user_size = len;
    region_registered = 1;
    capacity = SYS_DEFAULT_STAGING;
    head = 0;
    size = 0;
    for (size_t i = 0; i < SYS_MAX_STAGING; i++)
        staging[i] = 0;
}

void sys_env_set_privileged(int on)
{
    privileged = (on != 0);
}

/* Validate a user pointer: the whole range must lie inside the registered
 * region. All arithmetic is done on uintptr_t so no out-of-bounds C pointer
 * is ever formed. Returns 1 when usable. */
static int user_range_ok(uintptr_t addr, size_t len)
{
    uintptr_t base;
    size_t offset;

    if (!region_registered)
        return 0;
    base = (uintptr_t)user_base;
    if (addr < base)
        return 0;
    offset = (size_t)(addr - base);
    if (offset > user_size)
        return 0;
    return len <= user_size - offset;
}

/* Validate a length register: low half unsigned, at least 1, upper half
 * reserved and zero. Returns 1 when valid and stores the length in *out. */
static int length_ok(long reg, size_t *out)
{
    uint64_t v = (uint64_t)reg;

    if ((v >> 32) != 0)
        return 0;
    if ((uint32_t)v < 1u)
        return 0;
    *out = (size_t)(uint32_t)v;
    return 1;
}

static long do_push(uintptr_t addr, long reg)
{
    size_t len;
    size_t pos;

    if (!length_ok(reg, &len))
        return -SYS_EINVAL;
    if (!user_range_ok(addr, len))
        return -SYS_EFAULT;
    if (len > capacity - size)
        return -SYS_ENOSPC;

    pos = (head + size) % capacity;
    for (size_t i = 0; i < len; i++) {
        staging[pos] = ((const unsigned char *)addr)[i];
        pos = (pos + 1 == capacity) ? 0 : pos + 1;
    }
    size += len;
    return (long)size;
}

static long do_pop(uintptr_t addr, long reg)
{
    size_t len;
    size_t n;
    size_t pos;

    if (!length_ok(reg, &len))
        return -SYS_EINVAL;
    if (!user_range_ok(addr, len))
        return -SYS_EFAULT;

    n = (len < size) ? len : size;
    pos = head;
    for (size_t i = 0; i < n; i++) {
        ((unsigned char *)addr)[i] = staging[pos];
        pos = (pos + 1 == capacity) ? 0 : pos + 1;
    }
    head = pos;
    size -= n;
    if (size == 0)
        head = 0;
    return (long)n;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH:
        return do_push((uintptr_t)a0, a1);
    case SYS_POP:
        return do_pop((uintptr_t)a0, a1);
    case SYS_STAGE_SIZE:
        return (long)size;
    case SYS_LIMIT: {
        uint64_t v = (uint64_t)a0;

        if (!privileged)
            return -SYS_EPERM;
        if (v < 1u || v > (uint64_t)SYS_MAX_STAGING)
            return -SYS_EINVAL;
        if ((size_t)v < size)
            return -SYS_EINVAL;   /* cannot hold more than is staged */
        capacity = (size_t)v;
        return 0;
    }
    default:
        return -SYS_EINVAL;
    }
}
