#include "syscall.h"

#include <stdint.h>

static unsigned char stage[SYS_MAX_STAGING];
static unsigned char *user_memory;
static uintptr_t user_start;
static size_t user_length;
static size_t stage_length;
static size_t stage_capacity = SYS_DEFAULT_STAGING;
static int privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    size_t i;

    user_memory = user_base;
    user_start = (uintptr_t)user_base;
    user_length = user_size;
    if (user_base == NULL || user_size > UINTPTR_MAX - user_start)
        user_length = 0;
    stage_length = 0;
    stage_capacity = SYS_DEFAULT_STAGING;
    privileged = 0;
    for (i = 0; i < sizeof stage; ++i)
        stage[i] = 0;
}

void sys_env_set_privileged(int on)
{
    privileged = (on != 0);
}

static int valid_length(long word)
{
    return word > 0 && (unsigned long)word <= UINT32_MAX;
}

static int user_offset(long word, size_t length, size_t *offset)
{
    uintptr_t address = (uintptr_t)(unsigned long)word;
    uintptr_t distance;

    if (address == 0 || user_memory == NULL || address < user_start)
        return 0;
    distance = address - user_start;
    if (distance > user_length)
        return 0;
    *offset = (size_t)distance;
    return length <= user_length - *offset;
}

long sys_call(long number, long a0, long a1, long a2)
{
    size_t length;
    size_t offset;
    size_t count;
    size_t i;

    (void)a2;
    switch (number) {
    case SYS_PUSH:
        if (!valid_length(a1))
            return -SYS_EINVAL;
        length = (size_t)a1;
        if (!user_offset(a0, length, &offset))
            return -SYS_EFAULT;
        if (length > stage_capacity - stage_length)
            return -SYS_ENOSPC;
        for (i = 0; i < length; ++i)
            stage[stage_length + i] = user_memory[offset + i];
        stage_length += length;
        return (long)stage_length;

    case SYS_POP:
        if (!valid_length(a1))
            return -SYS_EINVAL;
        length = (size_t)a1;
        if (!user_offset(a0, length, &offset))
            return -SYS_EFAULT;
        count = length < stage_length ? length : stage_length;
        for (i = 0; i < count; ++i)
            user_memory[offset + i] = stage[i];
        for (i = count; i < stage_length; ++i)
            stage[i - count] = stage[i];
        stage_length -= count;
        for (i = stage_length; i < stage_length + count; ++i)
            stage[i] = 0;
        return (long)count;

    case SYS_STAGE_SIZE:
        return (long)stage_length;

    case SYS_LIMIT:
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        if ((size_t)a0 < stage_length)
            return -SYS_ENOSPC;
        stage_capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
