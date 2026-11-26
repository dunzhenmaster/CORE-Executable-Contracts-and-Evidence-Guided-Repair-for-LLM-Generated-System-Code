#include "syscall.h"

#include <stdint.h>
#include <string.h>

static unsigned char staging[SYS_MAX_STAGING];
static size_t staging_size;
static size_t staging_capacity = SYS_DEFAULT_STAGING;
static unsigned char *registered_base;
static size_t registered_size;
static int privileged;

/* Check the complete ABI field before narrowing it to a byte count. */
static int decode_length(long word, size_t *length)
{
    uint64_t value = (uint64_t)word;

    if (value == 0 || value > UINT32_MAX)
        return 0;
    *length = (size_t)value;
    return 1;
}

/* Subtraction avoids forming an overflowing end address. */
static int user_range(long word, size_t length, unsigned char **pointer)
{
    uintptr_t address = (uintptr_t)(unsigned long)word;
    uintptr_t base = (uintptr_t)registered_base;
    uintptr_t offset;

    if (registered_base == NULL || address < base)
        return 0;
    offset = address - base;
    if (offset > registered_size)
        return 0;
    if (length > registered_size - (size_t)offset)
        return 0;
    *pointer = registered_base + (size_t)offset;
    return 1;
}

void sys_init(unsigned char *user_base, size_t user_size)
{
    registered_base = NULL;
    registered_size = 0;
    if (user_base != NULL && user_size <= UINTPTR_MAX - (uintptr_t)user_base) {
        registered_base = user_base;
        registered_size = user_size;
    }
    memset(staging, 0, sizeof staging);
    staging_size = 0;
    staging_capacity = SYS_DEFAULT_STAGING;
    privileged = 0;
}

void sys_env_set_privileged(int on)
{
    privileged = on != 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    size_t length;
    size_t copied;
    unsigned char *user;

    (void)a2;
    switch (number) {
    case SYS_PUSH:
        if (!decode_length(a1, &length))
            return -SYS_EINVAL;
        if (!user_range(a0, length, &user))
            return -SYS_EFAULT;
        if (length > staging_capacity - staging_size)
            return -SYS_ENOSPC;
        memcpy(staging + staging_size, user, length);
        staging_size += length;
        return (long)staging_size;

    case SYS_POP:
        if (!decode_length(a1, &length))
            return -SYS_EINVAL;
        if (!user_range(a0, length, &user))
            return -SYS_EFAULT;
        copied = length < staging_size ? length : staging_size;
        if (copied != 0) {
            memcpy(user, staging, copied);
            staging_size -= copied;
            memmove(staging, staging + copied, staging_size);
            memset(staging + staging_size, 0, copied);
        }
        return (long)copied;

    case SYS_STAGE_SIZE:
        return (long)staging_size;

    case SYS_LIMIT:
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        /* A smaller capacity cannot discard bytes already queued. */
        if ((size_t)a0 < staging_size)
            return -SYS_ENOSPC;
        staging_capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
