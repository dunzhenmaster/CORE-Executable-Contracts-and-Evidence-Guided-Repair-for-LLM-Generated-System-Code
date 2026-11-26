#include "syscall.h"

#include <stdint.h>

/*
 * Simulated syscall layer. All kernel-side state lives in file-scope statics:
 * no system allocator, no threads, no access outside the registered user
 * region and the fixed staging buffer.
 */

static unsigned char *g_user_base;                /* registered user region  */
static size_t         g_user_size;
static unsigned char  g_staging[SYS_MAX_STAGING]; /* single staging buffer   */
static size_t         g_staged;                   /* bytes currently staged  */
static size_t         g_capacity;                 /* current staging cap     */
static int            g_privileged;               /* ambient privilege bit   */

void sys_init(unsigned char *user_base, size_t user_size)
{
    /* Register the user region and reset staging state (contract rule 19). */
    g_user_base = user_base;
    g_user_size = user_size;
    g_staged    = 0;
    g_capacity  = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    /* Environment simulation only; never read by PUSH/POP/STAGE_SIZE (r20). */
    g_privileged = on ? 1 : 0;
}

/*
 * Decode the 32-bit unsigned length carried in the low half of a register
 * (contract rules 1, 2, 7): reserved upper bits must be zero and the length
 * must be at least 1. Writes *out only on success; returns 0 or -SYS_EINVAL.
 */
static long decode_length(long word, uint32_t *out)
{
    if ((uint64_t)(unsigned long)word & 0xFFFFFFFF00000000ULL)
        return -SYS_EINVAL;                 /* reserved upper bits set       */

    uint32_t len = (uint32_t)(uint64_t)(unsigned long)word;
    if (len == 0)
        return -SYS_EINVAL;                 /* length must be at least 1     */

    *out = len;
    return 0;
}

/*
 * Validate that the whole [ptr, ptr+len) range lies inside the registered
 * user region (contract rule 3/8): covers the unregistered case, NULL,
 * out-of-region pointers, crossing the region end and address overflow.
 * Returns 0 when usable, -SYS_EFAULT otherwise.
 */
static long check_user_range(long ptr_word, uint32_t len)
{
    if (g_user_base == NULL || g_user_size == 0)
        return -SYS_EFAULT;                 /* no registered region (r19)    */

    uint64_t p    = (uint64_t)(uintptr_t)ptr_word;
    uint64_t base = (uint64_t)(uintptr_t)g_user_base;
    uint64_t end  = p + (uint64_t)len;

    if (end < p)                            /* p + len wrapped around        */
        return -SYS_EFAULT;
    if (p < base)                           /* starts before the region      */
        return -SYS_EFAULT;
    if (end - base > (uint64_t)g_user_size) /* crosses the region end        */
        return -SYS_EFAULT;

    return 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;                               /* no call uses a2               */

    switch (number) {
    case SYS_PUSH: {
        uint32_t len;
        long err = decode_length(a1, &len);
        if (err < 0)
            return err;                     /* r1, r2: -SYS_EINVAL           */

        err = check_user_range(a0, len);
        if (err < 0)
            return err;                     /* r3: -SYS_EFAULT               */

        /* r4: space is checked before any byte is touched, so a failure
         * leaves both the staging contents and user memory untouched.     */
        if ((size_t)len > g_capacity - g_staged)
            return -SYS_ENOSPC;

        const unsigned char *src = (const unsigned char *)(uintptr_t)a0;
        for (uint32_t i = 0; i < len; i++)
            g_staging[g_staged + i] = src[i]; /* r5: append at tail         */
        g_staged += (size_t)len;

        return (long)g_staged;              /* r5: staged size after push    */
    }

    case SYS_POP: {
        uint32_t len;
        long err = decode_length(a1, &len);
        if (err < 0)
            return err;                     /* r7: -SYS_EINVAL               */

        err = check_user_range(a0, len);
        if (err < 0)
            return err;                     /* r8: -SYS_EFAULT               */

        if (g_staged == 0)
            return 0;                       /* r9: empty queue, no-op ok     */

        /* r10: FIFO, take at most what is available. */
        size_t n = (size_t)len;
        if (n > g_staged)
            n = g_staged;

        unsigned char *dst = (unsigned char *)(uintptr_t)a0;
        for (size_t i = 0; i < n; i++)
            dst[i] = g_staging[i];          /* r12: exact staged bytes only  */

        /* Remove the popped bytes and shift the remainder to the head. */
        size_t remain = g_staged - n;
        for (size_t i = 0; i < remain; i++)
            g_staging[i] = g_staging[i + n];
        g_staged = remain;

        return (long)n;                     /* r10: bytes actually copied    */
    }

    case SYS_STAGE_SIZE:
        /* r13: ignore a0..a2; unregistered region naturally reports 0 (r19). */
        return (long)g_staged;

    case SYS_LIMIT: {
        if (!g_privileged)
            return -SYS_EPERM;              /* r14: state unchanged          */

        /* r15: 1 <= new <= SYS_MAX_STAGING and new >= currently staged. */
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;

        size_t new_cap = (size_t)a0;
        if (new_cap < g_staged)
            return -SYS_EINVAL;

        g_capacity = new_cap;               /* r16: effective immediately    */
        return 0;
    }

    default:
        return -SYS_EINVAL;                 /* r17: unknown call number      */
    }
}
