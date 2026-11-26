#include "syscall.h"

#include <stdint.h>

static unsigned char staging[SYS_MAX_STAGING];
static unsigned char *registered_base;
static size_t registered_size;
static size_t staged_size;
static size_t staging_capacity = SYS_DEFAULT_STAGING;
static int privileged;

/* Validate the complete requested range before accessing any user byte. */
static int user_range(long raw_address, size_t length, size_t *offset)
{
    uintptr_t address = (uintptr_t)(unsigned long)raw_address;
    uintptr_t base = (uintptr_t)registered_base;
    uintptr_t distance;

    if (registered_base == NULL || registered_size == 0 || address == 0)
        return 0;
    if (length > UINTPTR_MAX - address || address < base)
        return 0;
    distance = address - base;
    if (distance > registered_size)
        return 0;
    if (length > registered_size - (size_t)distance)
        return 0;
    *offset = (size_t)distance;
    return 1;
}

void sys_init(unsigned char *user_base, size_t user_size)
{
    registered_base = user_base;
    registered_size = user_size;
    staged_size = 0;
    staging_capacity = SYS_DEFAULT_STAGING;
    privileged = 0;
}

void sys_env_set_privileged(int on)
{
    privileged = (on != 0);
}

long sys_call(long number, long a0, long a1, long a2)
{
    size_t length;
    size_t offset;
    size_t copied;
    size_t i;
    unsigned char *user;

    (void)a2;
    switch (number) {
    case SYS_PUSH:
    case SYS_POP:
        if (a1 <= 0 || (unsigned long)a1 > UINT32_MAX)
            return -SYS_EINVAL;
        length = (size_t)a1;
        if (!user_range(a0, length, &offset))
            return -SYS_EFAULT;
        user = registered_base + offset;
        if (number == SYS_PUSH) {
            if (length > staging_capacity - staged_size)
                return -SYS_ENOSPC;
            for (i = 0; i < length; ++i)
                staging[staged_size + i] = user[i];
            staged_size += length;
            return (long)staged_size;
        }
        copied = length < staged_size ? length : staged_size;
        for (i = 0; i < copied; ++i)
            user[i] = staging[i];
        for (i = copied; i < staged_size; ++i)
            staging[i - copied] = staging[i];
        staged_size -= copied;
        return (long)copied;

    case SYS_STAGE_SIZE:
        return (long)staged_size;

    case SYS_LIMIT:
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING || (size_t)a0 < staged_size)
            return -SYS_EINVAL;
        staging_capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
