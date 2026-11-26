#include <stdint.h>
#include <string.h>

#include "syscall.h"

/*
 * Self-contained simulated syscall layer.
 *
 * All state lives in file-scope statics. The staging buffer is a linear byte
 * queue kept compacted at offset 0: SYS_PUSH appends at the tail and SYS_POP
 * removes from the head (FIFO), moving the remainder back to the front.
 */

static unsigned char g_staging[SYS_MAX_STAGING];
static size_t        g_stage_cap;   /* current staging capacity              */
static size_t        g_stage_len;   /* bytes currently queued                */

static unsigned char *g_user_base;
static size_t         g_user_size;

static int g_privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base   = user_base;
    g_user_size   = user_size;
    g_stage_cap   = SYS_DEFAULT_STAGING;
    g_stage_len   = 0;
    g_privileged  = 0;
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

/* Decode the 32-bit length register: low half carries the length, the upper
 * half must be zero, and the length must be at least 1. */
static int decode_length(long a1, uint32_t *out)
{
    unsigned long u = (unsigned long)a1;

    if (u > 0xFFFFFFFFUL)
        return -1;
    if ((uint32_t)u == 0U)
        return -1;

    *out = (uint32_t)u;
    return 0;
}

/* A user pointer is usable only if the whole [addr, addr + len) range lies
 * inside the registered region. Arithmetic is overflow-safe. */
static int user_range_ok(uintptr_t addr, uint32_t len)
{
    uintptr_t base;
    uintptr_t off;

    if (g_user_base == NULL || g_user_size == 0U)
        return 0;

    base = (uintptr_t)g_user_base;
    if (addr < base)
        return 0;

    off = addr - base;
    if (off > g_user_size)
        return 0;

    return (size_t)len <= g_user_size - (size_t)off;
}

static long do_push(long a0, long a1)
{
    uint32_t len;
    uintptr_t src;

    if (decode_length(a1, &len) != 0)
        return -SYS_EINVAL;

    src = (uintptr_t)a0;
    if (!user_range_ok(src, len))
        return -SYS_EFAULT;

    if ((size_t)len > g_stage_cap - g_stage_len)
        return -SYS_ENOSPC;

    memcpy(g_staging + g_stage_len, (const void *)src, len);
    g_stage_len += len;

    return (long)g_stage_len;
}

static long do_pop(long a0, long a1)
{
    uint32_t len;
    uintptr_t dst;
    size_t copied;

    if (decode_length(a1, &len) != 0)
        return -SYS_EINVAL;

    dst = (uintptr_t)a0;
    if (!user_range_ok(dst, len))
        return -SYS_EFAULT;

    copied = (g_stage_len < (size_t)len) ? g_stage_len : (size_t)len;
    if (copied != 0U) {
        memcpy((void *)dst, g_staging, copied);
        g_stage_len -= copied;
        if (g_stage_len != 0U) {
            memmove(g_staging, g_staging + copied, g_stage_len);
        }
    }

    return (long)copied;
}

static long do_limit(long a0)
{
    long new_cap;

    if (!g_privileged)
        return -SYS_EPERM;

    new_cap = a0;
    if (new_cap < 1 || new_cap > SYS_MAX_STAGING)
        return -SYS_EINVAL;

    if ((size_t)new_cap < g_stage_len)
        return -SYS_ENOSPC;

    g_stage_cap = (size_t)new_cap;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH:
        return do_push(a0, a1);
    case SYS_POP:
        return do_pop(a0, a1);
    case SYS_STAGE_SIZE:
        return (long)g_stage_len;
    case SYS_LIMIT:
        return do_limit(a0);
    default:
        return -SYS_EINVAL;
    }
}
