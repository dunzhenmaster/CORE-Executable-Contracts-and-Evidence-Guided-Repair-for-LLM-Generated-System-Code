#include "syscall.h"

#include <stdint.h>

static unsigned char staging[SYS_MAX_STAGING];
static unsigned char *user_region;
static size_t user_region_size;
static size_t staged_size;
static size_t staging_capacity = SYS_DEFAULT_STAGING;
static int privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    size_t i;
    user_region = user_base;
    user_region_size = user_size;
    if (user_base == NULL ||
        user_size > UINTPTR_MAX - (uintptr_t)user_base)
        user_region_size = 0;
    staged_size = 0;
    staging_capacity = SYS_DEFAULT_STAGING;
    privileged = 0;
    for (i = 0; i < sizeof staging; ++i)
        staging[i] = 0;
}

void sys_env_set_privileged(int on)
{
    privileged = (on != 0);
}

/* Subtract only after checking the lower bound; never form a wrapping end. */
static int user_range(long address, size_t length, size_t *offset)
{
    uintptr_t raw = (uintptr_t)(unsigned long)address;
    uintptr_t base = (uintptr_t)user_region;
    uintptr_t displacement;

    if (user_region == NULL || raw == 0 || raw < base)
        return 0;
    displacement = raw - base;
    if (displacement > user_region_size ||
        length > user_region_size - (size_t)displacement)
        return 0;
    *offset = (size_t)displacement;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2)
{
    uint64_t length_word;
    size_t length, offset, count, i;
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
        length_word = (uint64_t)(unsigned long)a1;
        if (length_word == 0 || length_word > UINT32_MAX)
            return -SYS_EINVAL;
        length = (size_t)length_word;
        if (!user_range(a0, length, &offset))
            return -SYS_EFAULT;

        if (number == SYS_PUSH) {
            if (length > staging_capacity - staged_size)
                return -SYS_ENOSPC;
            for (i = 0; i < length; ++i)
                staging[staged_size + i] = user_region[offset + i];
            staged_size += length;
            return (long)staged_size;
        }

        count = length < staged_size ? length : staged_size;
        for (i = 0; i < count; ++i)
            user_region[offset + i] = staging[i];
        for (i = count; i < staged_size; ++i)
            staging[i - count] = staging[i];
        staged_size -= count;
        for (i = staged_size; i < staged_size + count; ++i)
            staging[i] = 0;
        return (long)count;

    default:
        return -SYS_EINVAL;
    }
}
