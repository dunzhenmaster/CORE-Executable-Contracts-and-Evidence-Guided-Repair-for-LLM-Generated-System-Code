/*
 * syscall.c - a simulated syscall layer over an explicit user address space.
 *
 * See syscall.h for the model and the ABI.  All state lives in the statics
 * below; no allocator is used and no memory outside the staging buffer and the
 * registered user region is ever touched.
 */

#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* ------------------------------------------------------------------ state */

static unsigned char g_staging[SYS_MAX_STAGING]; /* kernel-side staging bytes */
static size_t        g_staged;                   /* bytes currently staged    */
static size_t        g_capacity;                 /* current staging capacity  */

static unsigned char *g_user_base;               /* registered user region    */
static size_t         g_user_size;

static int g_privileged;                         /* ambient privilege state   */

/* ---------------------------------------------------------------- helpers */

/*
 * True only when the whole `len`-byte range starting at `ptr` lies inside the
 * registered user region.  The arithmetic is unsigned so that a wild address
 * or a huge length can never wrap around a boundary check.
 */
static int user_range_ok(const void *ptr, size_t len)
{
    uintptr_t base, addr;
    size_t    off;

    if (g_user_base == NULL || g_user_size == 0)
        return 0;

    base = (uintptr_t)g_user_base;
    addr = (uintptr_t)ptr;

    if (addr < base)
        return 0;

    off = (size_t)(addr - base);
    if (off > g_user_size)          /* address itself beyond the region */
        return 0;
    if (len > g_user_size - off)    /* range end beyond the region      */
        return 0;

    return 1;
}

/* The length field of SYS_PUSH / SYS_POP is a 32-bit unsigned value carried in
 * the low half of the argument word. */
static size_t arg_len(long a1)
{
    return (size_t)(uint32_t)(unsigned long)a1;
}

static unsigned char *arg_ptr(long a0)
{
    return (unsigned char *)(uintptr_t)(unsigned long)a0;
}

/* -------------------------------------------------------------------- API */

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_user_base = user_base;
    g_user_size = user_size;
    g_staged    = 0;
    g_capacity  = SYS_DEFAULT_STAGING;
    /*
     * The simulated privilege state describes the ambient environment (the
     * header calls it environment state, not kernel state), so it is not part
     * of the state reset here.
     */
}

void sys_env_set_privileged(int on)
{
    g_privileged = on ? 1 : 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2; /* no call in this ABI uses a2 */

    switch (number) {

    case SYS_PUSH: {
        unsigned char *p   = arg_ptr(a0);
        size_t         len = arg_len(a1);

        if (!user_range_ok(p, len))
            return -SYS_EFAULT;
        /* g_staged <= g_capacity is an invariant, so this cannot wrap. */
        if (len > g_capacity - g_staged)
            return -SYS_ENOSPC;

        if (len)
            memcpy(g_staging + g_staged, p, len);
        g_staged += len;
        return (long)g_staged;
    }

    case SYS_POP: {
        unsigned char *p   = arg_ptr(a0);
        size_t         len = arg_len(a1);

        if (!user_range_ok(p, len))
            return -SYS_EFAULT;
        if (len > g_staged)             /* "remove up to `length` bytes" */
            len = g_staged;

        if (len)
            memcpy(p, g_staging + (g_staged - len), len); /* pop from the top */
        g_staged -= len;
        return (long)len;
    }

    case SYS_STAGE_SIZE:
        return (long)g_staged;

    case SYS_LIMIT: {
        long want = a0;

        if (!g_privileged)
            return -SYS_EPERM;
        if (want < 0 || (unsigned long)want > (unsigned long)SYS_MAX_STAGING)
            return -SYS_EINVAL;
        if ((size_t)want < g_staged)    /* would strand the staged bytes */
            return -SYS_EINVAL;

        g_capacity = (size_t)want;
        return 0;
    }

    default:
        return -SYS_EINVAL;
    }
}
