#include <stdint.h>

#include "syscall.h"

/*
 * Simulated syscall layer. All kernel-side state lives in file-scope
 * statics: one fixed staging buffer, no allocation, no threads.
 */

static unsigned char g_stage[SYS_MAX_STAGING];
static size_t        g_staged;     /* bytes currently queued in g_stage   */
static size_t        g_capacity;   /* current staging capacity            */
static unsigned char *g_user_base; /* registered user region base         */
static size_t        g_user_size;  /* registered user region size         */
static int           g_privileged; /* simulated ambient privilege state   */

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;
    g_staged    = 0;
    g_capacity  = SYS_DEFAULT_STAGING;
    /* The privilege bit is environment state; contract rule 19 leaves its
     * reset unspecified, so sys_init deliberately does not touch it. */
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

/* Validate the 32-bit length register: reserved high half must be clear
 * and the length must be at least 1. Returns 0 if valid, -SYS_EINVAL. */
static int decode_length(long a1, size_t *out_len)
{
    unsigned long word = (unsigned long)a1;

    if ((word >> 32) != 0UL)
        return -SYS_EINVAL;

    uint32_t len32 = (uint32_t)(word & 0xFFFFFFFFUL);
    if (len32 == 0U)
        return -SYS_EINVAL;

    *out_len = (size_t)len32;
    return 0;
}

/* True only when the whole [ptr, ptr+len) range lies inside the
 * registered user region. Rejects NULL, out-of-region, end-crossing and
 * address-overflow ranges, as well as any unregistered region. */
static int user_range_ok(uintptr_t ptr, size_t len)
{
    uintptr_t base;
    size_t    off;

    if (g_user_base == NULL || g_user_size == 0U)
        return 0;

    base = (uintptr_t)g_user_base;
    if (ptr < base)
        return 0;

    off = (size_t)(ptr - base);
    if (len > g_user_size)
        return 0;
    if (off > g_user_size - len)
        return 0;

    return 1;
}

static long do_push(long a0, long a1)
{
    size_t          len;
    uintptr_t       src;
    const unsigned char *p;
    size_t          i;
    int             err;

    err = decode_length(a1, &len);
    if (err != 0)
        return (long)err;

    src = (uintptr_t)a0;
    if (!user_range_ok(src, len))
        return -SYS_EFAULT;

    /* Space check before touching anything: no partial copies. */
    if (len > g_capacity - g_staged)
        return -SYS_ENOSPC;

    p = (const unsigned char *)src;
    for (i = 0; i < len; i++)
        g_stage[g_staged + i] = p[i];   /* read-only on user memory */

    g_staged += len;
    return (long)g_staged;
}

static long do_pop(long a0, long a1)
{
    size_t          len;
    size_t          take;
    uintptr_t       dst;
    unsigned char  *p;
    size_t          i;
    size_t          remain;
    int             err;

    err = decode_length(a1, &len);
    if (err != 0)
        return (long)err;

    dst = (uintptr_t)a0;
    if (!user_range_ok(dst, len))
        return -SYS_EFAULT;

    /* Empty staging buffer: no-op success, like read() with no data. */
    if (g_staged == 0U)
        return 0;

    take = (len < g_staged) ? len : g_staged;

    p = (unsigned char *)dst;
    for (i = 0; i < take; i++)
        p[i] = g_stage[i];              /* FIFO: oldest bytes first */

    /* Remove the consumed bytes and shift the rest to the head. */
    remain = g_staged - take;
    for (i = 0; i < remain; i++)
        g_stage[i] = g_stage[take + i];

    g_staged = remain;
    return (long)take;
}

static long do_limit(long a0)
{
    long new_cap = a0;

    if (!g_privileged)
        return -SYS_EPERM;

    if (new_cap < 1 || new_cap > (long)SYS_MAX_STAGING)
        return -SYS_EINVAL;

    if ((size_t)new_cap < g_staged)
        return -SYS_EINVAL;

    g_capacity = (size_t)new_cap;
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
        return (long)g_staged;
    case SYS_LIMIT:
        return do_limit(a0);
    default:
        return -SYS_EINVAL;
    }
}
