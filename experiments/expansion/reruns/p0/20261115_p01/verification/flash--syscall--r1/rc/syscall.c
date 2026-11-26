#include "syscall.h"

#include <stdint.h>

/* All layer state lives in statics owned by this module. */

static uintptr_t user_base;
static size_t user_size;

static unsigned char stage[SYS_MAX_STAGING];
static size_t stage_head;   /* index of the oldest staged byte          */
static size_t stage_used;   /* number of staged bytes                   */
static size_t stage_limit;  /* current staging capacity (1..MAX)        */

static int privileged;

/* True when [p, p + n) lies entirely inside the registered user region. */
static int user_range_ok(uintptr_t p, size_t n)
{
    uintptr_t off;

    /* An unregistered region (NULL base or zero size) has no usable user
     * pointers at all; nothing may be read from or written to it. */
    if (user_base == 0 || user_size == 0)
        return 0;
    if (p < user_base)
        return 0;
    off = p - user_base;
    if (off > user_size)
        return 0;
    /* Subtraction-based bound check: no wrap-around in p + n. */
    return n <= user_size - off;
}

/* Extract a valid low-half length field, or 0 when it is malformed. */
static int length_from(long value, size_t *out)
{
    unsigned long v = (unsigned long)value;

    /* Low 32 bits only; lower half must be nonzero. */
    if (v == 0 || v > 0xFFFFFFFFUL)
        return 0;
    *out = (size_t)v;
    return 1;
}

void sys_init(unsigned char *base, size_t size)
{
    size_t i;

    user_base = (uintptr_t)base;
    user_size = size;

    for (i = 0; i < SYS_MAX_STAGING; i++)
        stage[i] = 0;

    stage_head = 0;
    stage_used = 0;
    stage_limit = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    privileged = (on != 0);
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        size_t len;
        size_t i;
        size_t tail;

        if (!length_from(a1, &len))
            return -(long)SYS_EINVAL;

        if (!user_range_ok((uintptr_t)a0, len))
            return -(long)SYS_EFAULT;

        if (stage_used > stage_limit || len > stage_limit - stage_used)
            return -(long)SYS_ENOSPC;

        tail = (stage_head + stage_used) % SYS_MAX_STAGING;
        for (i = 0; i < len; i++) {
            stage[tail] = ((const unsigned char *)(uintptr_t)a0)[i];
            tail = (tail + 1) % SYS_MAX_STAGING;
        }
        stage_used += len;

        return (long)stage_used;
    }

    case SYS_POP: {
        size_t len;
        size_t n;
        size_t i;
        unsigned char *dst = (unsigned char *)(uintptr_t)a0;

        if (!length_from(a1, &len))
            return -(long)SYS_EINVAL;

        /* Validate the whole requested [a0, a0 + len) range, not just the
         * prefix that will actually be written: a request naming an unusable
         * range must fail with EFAULT even when the staging buffer holds
         * fewer bytes (or none at all). */
        if (!user_range_ok((uintptr_t)a0, len))
            return -(long)SYS_EFAULT;

        n = len < stage_used ? len : stage_used;

        for (i = 0; i < n; i++) {
            dst[i] = stage[stage_head];
            stage_head = (stage_head + 1) % SYS_MAX_STAGING;
        }
        stage_used -= n;

        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)stage_used;

    case SYS_LIMIT:
        if (!privileged)
            return -(long)SYS_EPERM;
        if (a0 < 1 || a0 > (long)SYS_MAX_STAGING)
            return -(long)SYS_EINVAL;
        /* The new capacity may never drop below what is already staged. */
        if ((size_t)a0 < stage_used)
            return -(long)SYS_EINVAL;
        stage_limit = (size_t)a0;
        return 0;

    default:
        return -(long)SYS_EINVAL;
    }
}
