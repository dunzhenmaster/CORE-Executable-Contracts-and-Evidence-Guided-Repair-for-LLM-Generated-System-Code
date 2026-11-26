#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* All kernel-side state lives here (contract.md section 1). */
static unsigned char staging[SYS_MAX_STAGING];
static size_t staged;                 /* bytes currently in the staging buffer */
static size_t capacity;               /* current staging capacity */

static unsigned char *user_base;      /* registered user region, or NULL */
static size_t user_size;

static int env_privileged;            /* simulated ambient privilege bit */

void sys_init(unsigned char *user_base_in, size_t user_size_in)
{
    user_base = user_base_in;
    user_size = user_size_in;
    staged = 0;
    capacity = SYS_DEFAULT_STAGING;
    /* contract.md rule 19: reset of the privilege bit is unspecified and
     * unchecked; leave it as the environment currently has it. */
}

void sys_env_set_privileged(int on)
{
    env_privileged = on ? 1 : 0;
}

/* Validate the length register: low 32 bits carry the length, the upper
 * half must be zero and the value must be >= 1 (contract.md rules 1, 2, 7).
 * Returns the length via *out_len. */
static int parse_length(long a1, size_t *out_len)
{
    unsigned long raw = (unsigned long)a1;

    if ((raw & 0xFFFFFFFFUL << 32) != 0)
        return -SYS_EINVAL;
    if ((raw >> 32) != 0) /* redundant on 64-bit, kept explicit */
        return -SYS_EINVAL;
    if (raw == 0)
        return -SYS_EINVAL;
    *out_len = (size_t)(uint32_t)raw;
    return 0;
}

/* True only if the whole [ptr, ptr+len) range lies inside the registered
 * user region (contract.md rule 3). */
static int user_range_ok(uintptr_t ptr, size_t len)
{
    uintptr_t base;
    size_t off;

    if (user_base == NULL || user_size == 0)
        return 0;
    base = (uintptr_t)user_base;
    if (ptr < base)
        return 0;
    off = (size_t)(ptr - base);
    if (off >= user_size)
        return 0;
    if (len > user_size - off)
        return 0;
    return 1;
}

static long sys_push(uintptr_t a0, long a1)
{
    size_t len;
    int rc = parse_length(a1, &len);

    if (rc != 0)
        return rc;
    if (!user_range_ok(a0, len))
        return -SYS_EFAULT;
    if (len > capacity - staged)   /* no partial copy (rule 4) */
        return -SYS_ENOSPC;

    memcpy(staging + staged, (const void *)a0, len);
    staged += len;
    return (long)staged;
}

static long sys_pop(uintptr_t a0, long a1)
{
    size_t len, n;
    int rc = parse_length(a1, &len);

    if (rc != 0)
        return rc;
    if (!user_range_ok(a0, len))
        return -SYS_EFAULT;
    if (staged == 0)
        return 0;                /* EOF-style no-op success (rule 9) */

    n = len < staged ? len : staged;
    memcpy((void *)a0, staging, n);
    memmove(staging, staging + n, staged - n);
    staged -= n;
    return (long)n;
}

static long sys_stage_size(void)
{
    return (long)staged;
}

static long sys_limit(long a0)
{
    if (!env_privileged)
        return -SYS_EPERM;       /* state unchanged (rule 14) */
    if (a0 < 1 || a0 > SYS_MAX_STAGING)
        return -SYS_EINVAL;
    if ((size_t)a0 < staged)
        return -SYS_EINVAL;      /* may not drop below staged bytes (rule 15) */
    capacity = (size_t)a0;
    return 0;
}

long sys_call(long number, long a0, long a1, long a2)
{
    (void)a2;
    switch (number) {
    case SYS_PUSH:
        return sys_push((uintptr_t)a0, a1);
    case SYS_POP:
        return sys_pop((uintptr_t)a0, a1);
    case SYS_STAGE_SIZE:
        return sys_stage_size();
    case SYS_LIMIT:
        return sys_limit(a0);
    default:
        return -SYS_EINVAL;
    }
}
