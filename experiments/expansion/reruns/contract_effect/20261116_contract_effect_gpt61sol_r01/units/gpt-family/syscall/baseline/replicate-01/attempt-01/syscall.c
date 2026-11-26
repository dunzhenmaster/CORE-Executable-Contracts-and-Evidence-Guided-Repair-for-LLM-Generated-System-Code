#include "syscall.h"

#include <stdint.h>

static unsigned char staging[SYS_MAX_STAGING];
static unsigned char *registered_base;
static size_t registered_size;
static size_t staged_size;
static size_t staging_capacity = SYS_DEFAULT_STAGING;
static int privileged;
static int region_valid;

void sys_init(unsigned char *user_base, size_t user_size)
{
    size_t i;
    uintptr_t base = (uintptr_t)user_base;

    registered_base = user_base;
    registered_size = user_size;
    region_valid = user_base != NULL && user_size != 0 &&
                   user_size - 1 <= UINTPTR_MAX - base;
    staged_size = 0;
    staging_capacity = SYS_DEFAULT_STAGING;
    privileged = 0;
    for (i = 0; i < sizeof staging; ++i)
        staging[i] = 0;
}

void sys_env_set_privileged(int on)
{
    privileged = on != 0;
}

/* Check by subtraction so neither the region end nor the range end wraps. */
static int user_range(long address_word, size_t length, size_t *offset)
{
    uintptr_t address = (uintptr_t)(unsigned long)address_word;
    uintptr_t base = (uintptr_t)registered_base;
    uintptr_t distance;

    if (!region_valid || address == 0 || address < base)
        return 0;
    distance = address - base;
    if (distance > registered_size ||
        length > registered_size - (size_t)distance)
        return 0;
    *offset = (size_t)distance;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2)
{
    size_t length, offset, count, i;
    unsigned long length_word;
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
        length_word = (unsigned long)a1;
        if (length_word == 0 || length_word > UINT32_MAX)
            return -SYS_EINVAL;
        length = (size_t)length_word;
        if (!user_range(a0, length, &offset))
            return -SYS_EFAULT;

        if (number == SYS_PUSH) {
            if (length > staging_capacity - staged_size)
                return -SYS_ENOSPC;
            for (i = 0; i < length; ++i)
                staging[staged_size + i] = registered_base[offset + i];
            staged_size += length;
            return (long)staged_size;
        }

        count = length < staged_size ? length : staged_size;
        for (i = 0; i < count; ++i)
            registered_base[offset + i] = staging[i];
        for (i = count; i < staged_size; ++i)
            staging[i - count] = staging[i];
        staged_size -= count;
        return (long)count;

    default:
        return -SYS_EINVAL;
    }
}
