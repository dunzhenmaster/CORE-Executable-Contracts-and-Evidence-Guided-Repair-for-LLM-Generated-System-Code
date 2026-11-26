#include "syscall.h"

#include <stdint.h>
#include <string.h>

/*
 * Simulated syscall layer.
 *
 * All state is module-private:
 *   - staging[]   : the kernel-side byte queue (kept compacted at index 0)
 *   - user_base / user_size : the registered user address space
 *   - stage_count : number of staged bytes currently held
 *   - stage_cap   : current staging capacity (SYS_DEFAULT_STAGING after init)
 *   - privileged  : simulated ambient privilege state
 */

static unsigned char staging[SYS_MAX_STAGING];
static uintptr_t user_base;
static size_t user_size;
static size_t stage_count;
static size_t stage_cap;
static int privileged;

void sys_init(unsigned char *base, size_t size)
{
    user_base = (uintptr_t)base;
    /* A NULL base registers no usable region at all. */
    user_size = (base != NULL) ? size : 0;
    stage_count = 0;
    stage_cap = SYS_DEFAULT_STAGING;
    /* The simulated privilege state is environment state, not part of the
     * staging state this call resets. */
}

void sys_env_set_privileged(int on)
{
    privileged = (on != 0);
}

/*
 * Decode the 32-bit length field carried in the low half of a register:
 * the upper half must be zero and the value must be at least 1.
 */
static int decode_len(long a1, size_t *out)
{
    unsigned long long v = (unsigned long long)a1;

    if ((v >> 32) != 0)
        return -SYS_EINVAL;
    if ((unsigned long long)(unsigned int)v == 0)
        return -SYS_EINVAL;

    *out = (size_t)(unsigned int)v;
    return 0;
}

/*
 * Accept a user pointer only if the whole [p, p+len) range lies inside the
 * registered region. Uses subtraction so that p+len cannot overflow.
 */
static int user_range(long a0, size_t len, unsigned char **out)
{
    uintptr_t p = (uintptr_t)a0;
    uintptr_t off;

    if (p < user_base)
        return -SYS_EFAULT;

    off = p - user_base;
    if (off > user_size)
        return -SYS_EFAULT;
    if (len > user_size - off)
        return -SYS_EFAULT;

    *out = (unsigned char *)p;
    return 0;
}

static long do_push(long a0, long a1)
{
    size_t len;
    unsigned char *p;
    int err;

    err = decode_len(a1, &len);
    if (err != 0)
        return err;

    err = user_range(a0, len, &p);
    if (err != 0)
        return err;

    if (len > stage_cap - stage_count)
        return -SYS_ENOSPC;

    memcpy(staging + stage_count, p, len);
    stage_count += len;

    return (long)stage_count;
}

static long do_pop(long a0, long a1)
{
    size_t len;
    size_t n;
    unsigned char *p;
    int err;

    err = decode_len(a1, &len);
    if (err != 0)
        return err;

    err = user_range(a0, len, &p);
    if (err != 0)
        return err;

    n = (len < stage_count) ? len : stage_count;
    if (n != 0) {
        memcpy(p, staging, n);
        memmove(staging, staging + n, stage_count - n);
        stage_count -= n;
    }

    return (long)n;
}

static long do_limit(long a0)
{
    unsigned long long v = (unsigned long long)a0;

    if (!privileged)
        return -SYS_EPERM;
    if (v < 1 || v > SYS_MAX_STAGING)
        return -SYS_EINVAL;
    /* Cannot shrink the capacity below what is already staged: the
     * requested capacity is not a valid argument in the current state. */
    if ((size_t)v < stage_count)
        return -SYS_EINVAL;

    stage_cap = (size_t)v;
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
        return (long)stage_count;
    case SYS_LIMIT:
        return do_limit(a0);
    default:
        return -SYS_EINVAL;
    }
}
