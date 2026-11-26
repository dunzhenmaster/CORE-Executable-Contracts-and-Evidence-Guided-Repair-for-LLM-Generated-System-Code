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
    user_region = user_base;
    user_region_size = user_size;
    staged_size = 0;
    staging_capacity = SYS_DEFAULT_STAGING;
    for (size_t i = 0; i < sizeof staging; ++i)
        staging[i] = 0;
}

void sys_env_set_privileged(int on)
{
    privileged = (on != 0);
}

/* Check integer address ranges without overflowing either endpoint. */
static int valid_user_range(uintptr_t address, size_t length)
{
    uintptr_t base = (uintptr_t)user_region;
    if (user_region == NULL || user_region_size == 0 || address == 0)
        return 0;
    if (user_region_size > UINTPTR_MAX - base)
        return 0;
    if (length > UINTPTR_MAX - address || address < base)
        return 0;
    uintptr_t offset = address - base;
    if (offset > user_region_size)
        return 0;
    return length <= user_region_size - offset;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH:
    case SYS_POP: {
        uint64_t length_word = (uint64_t)a1;
        if (length_word == 0 || length_word > UINT32_MAX)
            return -SYS_EINVAL;
        size_t length = (size_t)length_word;
        uintptr_t address = (uintptr_t)(unsigned long)a0;
        if (!valid_user_range(address, length))
            return -SYS_EFAULT;
        unsigned char *user = (unsigned char *)address;

        if (number == SYS_PUSH) {
            if (length > staging_capacity - staged_size)
                return -SYS_ENOSPC;
            for (size_t i = 0; i < length; ++i)
                staging[staged_size + i] = user[i];
            staged_size += length;
            return (long)staged_size;
        }

        size_t copied = length < staged_size ? length : staged_size;
        for (size_t i = 0; i < copied; ++i)
            user[i] = staging[i];
        size_t remaining = staged_size - copied;
        for (size_t i = 0; i < remaining; ++i)
            staging[i] = staging[copied + i];
        staged_size = remaining;
        return (long)copied;
    }
    case SYS_STAGE_SIZE:
        return (long)staged_size;
    case SYS_LIMIT:
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING ||
            (size_t)a0 < staged_size)
            return -SYS_EINVAL;
        staging_capacity = (size_t)a0;
        return 0;
    default:
        return -SYS_EINVAL;
    }
}
