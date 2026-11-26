#include "syscall.h"

#include <stdint.h>

static unsigned char staging[SYS_MAX_STAGING];
static unsigned char *user_memory;
static size_t user_extent;
static size_t staged;
static size_t capacity;
static int privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    size_t i;

    user_memory = user_base;
    user_extent = user_size;
    if (user_base == NULL || user_size > UINTPTR_MAX - (uintptr_t)user_base)
        user_extent = 0;
    staged = 0;
    capacity = SYS_DEFAULT_STAGING;
    privileged = 0;
    for (i = 0; i < SYS_MAX_STAGING; ++i)
        staging[i] = 0;
}

void sys_env_set_privileged(int on)
{
    privileged = on != 0;
}

static int valid_length(long word)
{
    return word > 0 && (uint64_t)word <= UINT32_MAX;
}

/* Subtract only after checking the ordering, avoiding wrapped endpoints. */
static int user_offset(long address, size_t length, size_t *offset)
{
    uintptr_t pointer = (uintptr_t)(unsigned long)address;
    uintptr_t base = (uintptr_t)user_memory;
    uintptr_t delta;

    if (pointer == 0 || user_memory == NULL || pointer < base)
        return 0;
    delta = pointer - base;
    if (delta > user_extent || length > user_extent - (size_t)delta)
        return 0;
    *offset = (size_t)delta;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2)
{
    size_t length;
    size_t offset;
    size_t count;
    size_t i;

    (void)a2;
    switch (number) {
    case SYS_STAGE_SIZE:
        return (long)staged;

    case SYS_LIMIT:
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        if ((size_t)a0 < staged)
            return -SYS_ENOSPC;
        capacity = (size_t)a0;
        return 0;

    case SYS_PUSH:
    case SYS_POP:
        if (!valid_length(a1))
            return -SYS_EINVAL;
        length = (size_t)a1;
        if (!user_offset(a0, length, &offset))
            return -SYS_EFAULT;

        if (number == SYS_PUSH) {
            if (length > capacity - staged)
                return -SYS_ENOSPC;
            for (i = 0; i < length; ++i)
                staging[staged + i] = user_memory[offset + i];
            staged += length;
            return (long)staged;
        }

        count = length < staged ? length : staged;
        for (i = 0; i < count; ++i)
            user_memory[offset + i] = staging[i];
        for (i = count; i < staged; ++i)
            staging[i - count] = staging[i];
        staged -= count;
        return (long)count;

    default:
        return -SYS_EINVAL;
    }
}
