#include <stdint.h>
#include <string.h>

#include "syscall.h"

/*
 * All kernel-side state lives in these file-scope statics.  No allocator,
 * no threads, no memory outside this staging buffer and the registered
 * user region is ever touched (contract section 1, rule 21).
 */
static unsigned char g_stage[SYS_MAX_STAGING];
static size_t        g_staged; /* bytes currently queued in g_stage   */
static size_t        g_cap;    /* current staging capacity            */
static unsigned char *g_base;  /* registered user region base         */
static size_t        g_size;   /* registered user region size         */
static int           g_priv;   /* simulated ambient privilege bit     */

/*
 * A raw address is a usable user pointer only if the whole range
 * [addr, addr+len) lies inside the registered region (contract rule 3).
 * Rejects the unregistered case (rule 19) and address-end overflow.
 */
static int region_ok(long addr, uint32_t len)
{
    uintptr_t p;
    uintptr_t base;
    uintptr_t end;
    uintptr_t region_end;

    if (g_base == NULL || g_size == 0)
        return 0;

    p    = (uintptr_t)addr;
    base = (uintptr_t)g_base;
    end  = p + (uintptr_t)len;

    /* catch a0 + len wrapping around the address space */
    if (len != 0 && end < p)
        return 0;

    region_end = base + g_size;
    if (region_end < base)
        return 0;

    return p >= base && end <= region_end;
}

void sys_init(unsigned char *user_base, size_t user_size)
{
    g_base   = user_base;
    g_size   = user_size;
    g_staged = 0;
    g_cap    = SYS_DEFAULT_STAGING;
    /* rule 19: resetting the environment privilege bit is unspecified. */
}

void sys_env_set_privileged(int on)
{
    g_priv = on;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH:
    case SYS_POP: {
        uint32_t len;
        unsigned char *u;

        /* rules 1/7: the length register is a 32-bit unsigned value in the
         * low half; any high bit set is -SYS_EINVAL (no silent truncation). */
        if ((a1 & ~0xffffffffL) != 0)
            return -SYS_EINVAL;

        len = (uint32_t)(a1 & 0xffffffffL);
        if (len == 0) /* rules 2/7: length must be at least 1 */
            return -SYS_EINVAL;

        /* rules 3/8: the full designated range must be inside the region */
        if (!region_ok(a0, len))
            return -SYS_EFAULT;

        u = (unsigned char *)(uintptr_t)a0;

        if (number == SYS_PUSH) {
            /* rule 4: no space -> -SYS_ENOSPC with no partial copy and
             * no state change; the check happens before any touch. */
            if ((size_t)len > g_cap - g_staged)
                return -SYS_ENOSPC;

            /* rule 5: append at the tail; rule 6: user memory untouched */
            memcpy(g_stage + g_staged, u, len);
            g_staged += (size_t)len;
            return (long)g_staged;
        }

        /* SYS_POP */
        /* rule 9: empty staging queue is a successful no-op returning 0.
         * Reached only after the pointer check, so an unregistered region
         * still yields -SYS_EFAULT per rule 19. */
        if (g_staged == 0)
            return 0;

        {
            /* rule 10: FIFO, copy at most what is queued */
            size_t n = ((size_t)len < g_staged) ? (size_t)len : g_staged;

            memcpy(u, g_stage, n);                 /* rule 12: exact bytes  */
            memmove(g_stage, g_stage + n,          /* remaining shift down  */
                    g_staged - n);
            g_staged -= n;
            /* rule 11: only the first n user bytes are written */
            return (long)n;
        }
    }

    case SYS_STAGE_SIZE:
        /* rule 13: ignore all arguments */
        return (long)g_staged;

    case SYS_LIMIT: {
        /* rule 14: privilege is required; failure leaves state unchanged */
        if (!g_priv)
            return -SYS_EPERM;

        /* rule 15: 1 <= new <= SYS_MAX_STAGING and new >= staged bytes */
        if (a0 < 1 || a0 > (long)SYS_MAX_STAGING ||
            (size_t)a0 < g_staged)
            return -SYS_EINVAL;

        /* rule 16: new capacity takes effect immediately; shrinking is
         * allowed as long as it still holds the queued bytes. */
        g_cap = (size_t)a0;
        return 0;
    }

    default:
        /* rule 17 */
        return -SYS_EINVAL;
    }
}
