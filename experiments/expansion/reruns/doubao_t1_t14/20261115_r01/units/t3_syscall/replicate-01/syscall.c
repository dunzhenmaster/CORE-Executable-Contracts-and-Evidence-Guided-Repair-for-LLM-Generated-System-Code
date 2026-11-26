#include <stdint.h>
#include <string.h>

#include "syscall.h"

/*
 * All layer state lives in file-scope statics: the registered user region,
 * one circular byte queue (the staging buffer), its current capacity, and
 * the simulated privilege flag.
 */
static unsigned char g_stage[SYS_MAX_STAGING];

static unsigned char *g_user_base;
static size_t         g_user_size;

static size_t g_capacity;   /* active staging limit, <= SYS_MAX_STAGING */
static size_t g_head;       /* index of the oldest queued byte          */
static size_t g_count;      /* number of bytes currently queued         */

static int g_privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;

    g_capacity = SYS_DEFAULT_STAGING;
    g_head = 0;
    g_count = 0;

    /* deny by default until the environment grants privilege */
    g_privileged = 0;
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

/* Validate the length register: low 32 bits hold a uint32 length >= 1,
 * the upper half must be zero. Returns 0 and stores the length on success. */
static int decode_length(long reg, uint32_t *out)
{
    uint64_t word = (uint64_t)reg;

    if ((word >> 32) != 0U)
        return -SYS_EINVAL;

    uint32_t len = (uint32_t)(word & 0xFFFFFFFFU);
    if (len < 1U)
        return -SYS_EINVAL;

    *out = len;
    return 0;
}

/* A user pointer is usable only when the whole [p, p+len) range lies inside
 * the registered region. Wrapped-overflow ranges are rejected. */
static int user_range_ok(uintptr_t p, uint32_t len)
{
    if (g_user_base == NULL || g_user_size == 0U)
        return 0;

    uintptr_t base = (uintptr_t)g_user_base;
    uintptr_t limit = base + g_user_size;

    if (p < base || p > limit)
        return 0;

    /* guard against p + len wrapping around the address space */
    if ((uintptr_t)len > (uintptr_t)-1 - p)
        return 0;

    uintptr_t end = p + (uintptr_t)len;
    return end <= limit;
}

static void stage_write(size_t tail, const unsigned char *src, size_t n)
{
    size_t first = SYS_MAX_STAGING - tail;

    if (n <= first) {
        memcpy(g_stage + tail, src, n);
    } else {
        memcpy(g_stage + tail, src, first);
        memcpy(g_stage, src + first, n - first);
    }
}

static void stage_read(unsigned char *dst, size_t n)
{
    size_t first = SYS_MAX_STAGING - g_head;

    if (n <= first) {
        memcpy(dst, g_stage + g_head, n);
    } else {
        memcpy(dst, g_stage + g_head, first);
        memcpy(dst + first, g_stage, n - first);
    }
}

static long do_push(long a0, long a1)
{
    uint32_t len;
    int err = decode_length(a1, &len);
    if (err != 0)
        return err;

    uintptr_t up = (uintptr_t)a0;
    if (!user_range_ok(up, len))
        return -SYS_EFAULT;

    /* addition form stays correct even if a prior SYS_LIMIT shrank the
     * capacity below the currently queued byte count */
    if (g_count + (size_t)len > g_capacity)
        return -SYS_ENOSPC;

    size_t tail = (g_head + g_count) % SYS_MAX_STAGING;
    stage_write(tail, (const unsigned char *)up, (size_t)len);
    g_count += (size_t)len;

    return (long)g_count;
}

static long do_pop(long a0, long a1)
{
    uint32_t len;
    int err = decode_length(a1, &len);
    if (err != 0)
        return err;

    uintptr_t up = (uintptr_t)a0;
    if (!user_range_ok(up, len))
        return -SYS_EFAULT;

    size_t n = (size_t)len;
    if (n > g_count)
        n = g_count;

    if (n != 0U) {
        stage_read((unsigned char *)up, n);
        g_head = (g_head + n) % SYS_MAX_STAGING;
        g_count -= n;
    }

    return (long)n;
}

static long do_limit(long a0)
{
    if (!g_privileged)
        return -SYS_EPERM;

    long wanted = a0;
    if (wanted < 1 || wanted > SYS_MAX_STAGING)
        return -SYS_EINVAL;

    g_capacity = (size_t)wanted;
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
        return (long)g_count;
    case SYS_LIMIT:
        return do_limit(a0);
    default:
        return -SYS_EINVAL;
    }
}
