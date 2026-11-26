#include "syscall.h"

#include <stdint.h>
#include <string.h>

/*
 * Simulated syscall layer.
 *
 * All state lives in statics owned by this module:
 *   - one staging buffer, physically sized to SYS_MAX_STAGING; the logical
 *     capacity starts at SYS_DEFAULT_STAGING and may be changed via SYS_LIMIT;
 *   - the registered user region (base pointer + size);
 *   - the ambient simulated privilege bit (environment, not part of the ABI).
 *
 * No system allocator, no threads, no signals/atomics: the only memory this
 * module touches is the staging buffer and the registered user region.
 */

static unsigned char staging[SYS_MAX_STAGING];
static size_t staged_count;                 /* bytes currently in the queue  */
static size_t staging_capacity;             /* logical capacity limit        */

static unsigned char *user_base;            /* NULL => region unregistered   */
static size_t user_size;                    /* 0   => region unregistered    */

static int env_privileged;

void sys_init(unsigned char *base, size_t size)
{
    user_base = base;
    user_size = size;
    staged_count = 0;
    staging_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on)
{
    env_privileged = on ? 1 : 0;
}

/*
 * Validate that [addr, addr+len) lies entirely inside the registered user
 * region. On success store the offset of addr relative to the region base.
 * All arithmetic is unsigned and no `addr + len` sum is ever formed, so
 * wrapping addresses (NULL, negative-as-unsigned, end-of-region overrun,
 * addr+len overflow) are all rejected.
 */
static int user_range_offset(unsigned long addr, size_t len, size_t *offset_out)
{
    unsigned long base;
    size_t offset;

    if (user_base == NULL || user_size == 0)
        return 0;
    base = (unsigned long)(uintptr_t)user_base;
    if (addr < base)
        return 0;
    offset = (size_t)(addr - base);
    if (offset > user_size)
        return 0;
    if (len > user_size - offset)
        return 0;
    *offset_out = offset;
    return 1;
}

/*
 * The length register carries a 32-bit unsigned value in its low half; bits
 * above bit 31 are reserved and must be zero (no silent truncation), and the
 * length itself must be at least 1.
 */
static int length_field_invalid(unsigned long raw, uint32_t *len_out)
{
    if ((raw >> 32) != 0)
        return 1;
    *len_out = (uint32_t)raw;
    return *len_out == 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        uint32_t len;
        size_t offset;

        if (length_field_invalid((unsigned long)a1, &len))
            return -SYS_EINVAL;
        if (!user_range_offset((unsigned long)a0, (size_t)len, &offset))
            return -SYS_EFAULT;
        if ((size_t)len > staging_capacity - staged_count)
            return -SYS_ENOSPC;         /* no partial copy: nothing touched */

        memcpy(staging + staged_count, user_base + offset, (size_t)len);
        staged_count += (size_t)len;
        return (long)staged_count;
    }

    case SYS_POP: {
        uint32_t len;
        size_t offset;
        size_t n;

        if (length_field_invalid((unsigned long)a1, &len))
            return -SYS_EINVAL;
        if (!user_range_offset((unsigned long)a0, (size_t)len, &offset))
            return -SYS_EFAULT;
        if (staged_count == 0)
            return 0;                   /* empty queue: no-op success */

        n = ((size_t)len < staged_count) ? (size_t)len : staged_count;
        memcpy(user_base + offset, staging, n);          /* FIFO head */
        memmove(staging, staging + n, staged_count - n); /* shift rest */
        staged_count -= n;
        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)staged_count;

    case SYS_LIMIT:
        if (!env_privileged)
            return -SYS_EPERM;          /* state unchanged */
        if (a0 < 1 || a0 > (long)SYS_MAX_STAGING || (size_t)a0 < staged_count)
            return -SYS_EINVAL;         /* state unchanged */
        staging_capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
