#include <stdint.h>
#include <string.h>

#include "syscall.h"

/*
 * Simulated syscall layer. All kernel-side state lives in file-scope statics:
 * the registered user region, one circular byte queue used as the staging
 * buffer, and the ambient privilege flag.
 */

static unsigned char *g_user_base;
static size_t         g_user_size;

static unsigned char  g_stage[SYS_MAX_STAGING];
static size_t         g_stage_cap;    /* current staging capacity           */
static size_t         g_stage_head;   /* index of the oldest queued byte    */
static size_t         g_stage_count;  /* number of queued bytes             */

static int            g_privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base   = user_base;
    g_user_size   = user_size;
    g_stage_cap   = SYS_DEFAULT_STAGING;
    g_stage_head  = 0;
    g_stage_count = 0;
    g_privileged  = 0;
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

/* Return 1 if the inclusive byte range [ptr, ptr+len) lies entirely inside the
 * registered user region. Overflow-safe using unsigned arithmetic. */
static int user_range_ok(uintptr_t ptr, size_t len)
{
    uintptr_t base = (uintptr_t)g_user_base;
    uintptr_t size = (uintptr_t)g_user_size;

    if (ptr < base)
        return 0;
    if (len > size)
        return 0;
    if (ptr - base > size - len)
        return 0;
    return 1;
}

/* Validate the packed length register: low 32 bits are the length (>= 1),
 * the upper half must be zero. Returns 0 and stores the length on success. */
static int decode_length(long reg, uint32_t *out_len)
{
    if ((reg & ~(long)0xFFFFFFFFL) != 0)
        return -SYS_EINVAL;

    uint32_t len = (uint32_t)(reg & 0xFFFFFFFFL);
    if (len == 0)
        return -SYS_EINVAL;

    *out_len = len;
    return 0;
}

static long do_push(long a0, long a1)
{
    uint32_t len;
    int err = decode_length(a1, &len);
    if (err < 0)
        return err;

    uintptr_t src = (uintptr_t)a0;
    if (!user_range_ok(src, len))
        return -SYS_EFAULT;

    if (g_stage_count + len > g_stage_cap)
        return -SYS_ENOSPC;

    const unsigned char *from = (const unsigned char *)src;
    size_t tail = (g_stage_head + g_stage_count) % g_stage_cap;
    for (uint32_t i = 0; i < len; i++) {
        g_stage[tail] = from[i];
        tail++;
        if (tail == g_stage_cap)
            tail = 0;
    }
    g_stage_count += len;
    return (long)g_stage_count;
}

static long do_pop(long a0, long a1)
{
    uint32_t len;
    int err = decode_length(a1, &len);
    if (err < 0)
        return err;

    uintptr_t dst = (uintptr_t)a0;
    if (!user_range_ok(dst, len))
        return -SYS_EFAULT;

    size_t n = len;
    if (n > g_stage_count)
        n = g_stage_count;

    unsigned char *to = (unsigned char *)dst;
    size_t head = g_stage_head;
    for (size_t i = 0; i < n; i++) {
        to[i] = g_stage[head];
        head++;
        if (head == g_stage_cap)
            head = 0;
    }
    g_stage_head  = head;
    g_stage_count -= n;
    return (long)n;
}

static long do_limit(long a0)
{
    if (!g_privileged)
        return -SYS_EPERM;

    long new_cap = a0;
    if (new_cap < 1 || new_cap > SYS_MAX_STAGING)
        return -SYS_EINVAL;

    size_t cap = (size_t)new_cap;

    /* Linearize the currently queued bytes at the front of the buffer so the
     * queue layout stays valid under the new capacity. The spec states no
     * other validity condition for the capacity, so a shrink is accepted;
     * the head prefix that still fits is retained, preserving FIFO order. */
    unsigned char tmp[SYS_MAX_STAGING];
    size_t head = g_stage_head;
    for (size_t i = 0; i < g_stage_count; i++) {
        tmp[i] = g_stage[head];
        head++;
        if (head == g_stage_cap)
            head = 0;
    }
    if (g_stage_count > cap)
        g_stage_count = cap;
    memcpy(g_stage, tmp, g_stage_count);

    g_stage_cap  = cap;
    g_stage_head = 0;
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
        return (long)g_stage_count;
    case SYS_LIMIT:
        return do_limit(a0);
    default:
        return -SYS_EINVAL;
    }
}
