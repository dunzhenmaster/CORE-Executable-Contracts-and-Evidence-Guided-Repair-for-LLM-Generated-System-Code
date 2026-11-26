#include "syscall.h"

#include <stdint.h>

static unsigned char staging[SYS_MAX_STAGING];
static size_t staged_size;
static size_t staging_capacity = SYS_DEFAULT_STAGING;
static uintptr_t region_base;
static size_t region_size;
static int privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    size_t i;
    region_base = (uintptr_t)user_base;
    region_size = user_size;
    if (user_base == NULL ||
        (user_size != 0 && user_size - 1 > UINTPTR_MAX - region_base)) {
        region_base = 0;
        region_size = 0;
    }
    staged_size = 0;
    staging_capacity = SYS_DEFAULT_STAGING;
    privileged = 0;
    for (i = 0; i < SYS_MAX_STAGING; ++i)
        staging[i] = 0;
}

void sys_env_set_privileged(int on)
{
    privileged = on != 0;
}

static int user_range_valid(uintptr_t address, size_t length)
{
    uintptr_t offset;
    if (address == 0 || region_base == 0 || address < region_base)
        return 0;
    offset = address - region_base;
    if (offset > region_size || length > region_size - offset)
        return 0;
    if (length != 0 && length - 1 > UINTPTR_MAX - address)
        return 0;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2)
{
    uint64_t length_word;
    size_t length, count, i;
    uintptr_t address;
    unsigned char *user;
    (void)a2;

    switch (number) {
    case SYS_STAGE_SIZE:
        return (long)staged_size;

    case SYS_LIMIT:
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        if ((size_t)a0 < staged_size)
            return -SYS_ENOSPC;
        staging_capacity = (size_t)a0;
        return 0;

    case SYS_PUSH:
    case SYS_POP:
        length_word = (uint64_t)a1;
        if (length_word == 0 || length_word > UINT32_MAX)
            return -SYS_EINVAL;
        length = (size_t)length_word;
        address = (uintptr_t)(unsigned long)a0;
        if (!user_range_valid(address, length))
            return -SYS_EFAULT;
        user = (unsigned char *)address;
        if (number == SYS_PUSH) {
            if (length > staging_capacity - staged_size)
                return -SYS_ENOSPC;
            for (i = 0; i < length; ++i)
                staging[staged_size + i] = user[i];
            staged_size += length;
            return (long)staged_size;
        }
        count = length < staged_size ? length : staged_size;
        for (i = 0; i < count; ++i)
            user[i] = staging[i];
        for (i = count; i < staged_size; ++i)
            staging[i - count] = staging[i];
        staged_size -= count;
        return (long)count;

    default:
        return -SYS_EINVAL;
    }
}
