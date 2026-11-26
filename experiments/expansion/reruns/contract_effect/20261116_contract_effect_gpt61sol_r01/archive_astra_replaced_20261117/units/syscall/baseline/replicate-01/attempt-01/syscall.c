#include "syscall.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>

static unsigned char *g_user_base;
static size_t g_user_size;
static unsigned char g_staging[SYS_MAX_STAGING];
static size_t g_capacity = SYS_DEFAULT_STAGING;
static size_t g_size;
static int g_privileged;

static int decode_u32_length(long word, size_t *length_out) {
    uint64_t bits;

    if (word <= 0) {
        return 0;
    }

    bits = (uint64_t)(unsigned long)word;
    if ((bits >> 32) != 0) {
        return 0;
    }

    if ((uint32_t)bits == 0) {
        return 0;
    }

    *length_out = (size_t)(uint32_t)bits;
    return 1;
}

static int user_range_ok(long address_word, size_t length,
                         unsigned char **pointer_out) {
    uintptr_t base;
    uintptr_t address;
    uintptr_t offset;
    size_t offset_size;

    if (g_user_base == NULL) {
        return 0;
    }

    base = (uintptr_t)g_user_base;
    if ((uintptr_t)g_user_size > UINTPTR_MAX - base) {
        return 0;
    }

    address = (uintptr_t)(unsigned long)address_word;
    if (address < base) {
        return 0;
    }

    offset = address - base;
    if (offset > (uintptr_t)g_user_size) {
        return 0;
    }

    offset_size = (size_t)offset;
    if (offset_size > g_user_size ||
        length > g_user_size - offset_size) {
        return 0;
    }

    if (pointer_out != NULL) {
        *pointer_out = g_user_base + offset_size;
    }
    return 1;
}

static void staging_append(const unsigned char *source, size_t length) {
    memmove(g_staging + g_size, source, length);
    g_size += length;
}

static size_t staging_take(unsigned char *destination, size_t length) {
    size_t copied = length;

    if (copied > g_size) {
        copied = g_size;
    }

    if (copied != 0) {
        memmove(destination, g_staging, copied);
        if (copied < g_size) {
            memmove(g_staging, g_staging + copied, g_size - copied);
        }
        g_size -= copied;
    }

    return copied;
}

void sys_init(unsigned char *user_base, size_t user_size) {
    g_user_base = user_base;
    g_user_size = user_size;
    g_capacity = SYS_DEFAULT_STAGING;
    g_size = 0;
    memset(g_staging, 0, sizeof g_staging);
}

void sys_env_set_privileged(int on) {
    g_privileged = (on != 0);
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        size_t length;
        unsigned char *user_pointer;

        if (!decode_u32_length(a1, &length)) {
            return -SYS_EINVAL;
        }
        if (!user_range_ok(a0, length, &user_pointer)) {
            return -SYS_EFAULT;
        }
        if (length > g_capacity - g_size) {
            return -SYS_ENOSPC;
        }

        staging_append(user_pointer, length);
        return (long)g_size;
    }

    case SYS_POP: {
        size_t length;
        unsigned char *user_pointer;

        if (!decode_u32_length(a1, &length)) {
            return -SYS_EINVAL;
        }
        if (!user_range_ok(a0, length, &user_pointer)) {
            return -SYS_EFAULT;
        }

        return (long)staging_take(user_pointer, length);
    }

    case SYS_STAGE_SIZE:
        return (long)g_size;

    case SYS_LIMIT: {
        uint64_t capacity_bits;
        size_t new_capacity;

        if (!g_privileged) {
            return -SYS_EPERM;
        }
        if (a0 <= 0) {
            return -SYS_EINVAL;
        }

        capacity_bits = (uint64_t)(unsigned long)a0;
        if (capacity_bits > SYS_MAX_STAGING) {
            return -SYS_EINVAL;
        }

        new_capacity = (size_t)capacity_bits;
        if (new_capacity < g_size) {
            return -SYS_ENOSPC;
        }

        g_capacity = new_capacity;
        return 0;
    }

    default:
        return -SYS_EINVAL;
    }
}
