#include "syscall.h"

#include <stdint.h>
#include <string.h>

static unsigned char staging[SYS_MAX_STAGING];
static unsigned char *user_region;
static size_t user_region_size;
static size_t staged_size;
static size_t staging_capacity = SYS_DEFAULT_STAGING;
static int region_usable;
static int privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    uintptr_t base = (uintptr_t)user_base;

    user_region = user_base;
    user_region_size = user_size;
    region_usable = user_base != NULL && user_size <= UINTPTR_MAX - base;
    staged_size = 0;
    staging_capacity = SYS_DEFAULT_STAGING;
    privileged = 0;
    memset(staging, 0, sizeof staging);
}

void sys_env_set_privileged(int on)
{
    privileged = on != 0;
}

static int decode_length(long word, size_t *length)
{
    uint64_t raw = (uint64_t)word;

    if (raw == 0 || raw > UINT32_MAX)
        return 0;
    *length = (size_t)raw;
    return 1;
}

static int user_range(long word, size_t length, unsigned char **pointer)
{
    uintptr_t address = (uintptr_t)(unsigned long)word;
    uintptr_t base = (uintptr_t)user_region;
    uintptr_t displacement;
    size_t offset;

    if (!region_usable || address == 0 || address < base)
        return 0;
    displacement = address - base;
    if (displacement > user_region_size)
        return 0;
    offset = (size_t)displacement;
    /* Subtraction avoids overflow in address + length. */
    if (length > user_region_size - offset)
        return 0;
    *pointer = user_region + offset;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2)
{
    size_t length;
    size_t copied;
    unsigned char *pointer;

    (void)a2;
    switch (number) {
    case SYS_PUSH:
        if (!decode_length(a1, &length))
            return -SYS_EINVAL;
        if (!user_range(a0, length, &pointer))
            return -SYS_EFAULT;
        if (length > staging_capacity - staged_size)
            return -SYS_ENOSPC;
        memcpy(staging + staged_size, pointer, length);
        staged_size += length;
        return (long)staged_size;

    case SYS_POP:
        if (!decode_length(a1, &length))
            return -SYS_EINVAL;
        /* Validate the entire caller-designated range, even for a short pop. */
        if (!user_range(a0, length, &pointer))
            return -SYS_EFAULT;
        copied = length < staged_size ? length : staged_size;
        if (copied != 0) {
            memcpy(pointer, staging, copied);
            staged_size -= copied;
            memmove(staging, staging + copied, staged_size);
        }
        return (long)copied;

    case SYS_STAGE_SIZE:
        return (long)staged_size;

    case SYS_LIMIT:
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        /* A capacity change must not discard bytes already in the queue. */
        if ((size_t)a0 < staged_size)
            return -SYS_ENOSPC;
        staging_capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
