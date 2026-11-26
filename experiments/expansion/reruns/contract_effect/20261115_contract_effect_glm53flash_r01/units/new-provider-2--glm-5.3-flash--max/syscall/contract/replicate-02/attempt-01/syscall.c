#include <stdint.h>
#include <string.h>

#include "syscall.h"

/*
 * Simulated syscall layer.
 *
 * Kernel-side state (all static, no allocator, no threads):
 *   - staging[]           : the one staging buffer, FIFO byte queue kept
 *                           contiguous from index 0 (remaining bytes shift
 *                           forward on POP, per contract rule 10).
 *   - staged_bytes        : number of bytes currently staged (0..capacity).
 *   - capacity            : current staging capacity (1..SYS_MAX_STAGING).
 *   - user_base/user_size : the registered user region.
 *   - privileged          : simulated environment privilege bit (only SYS_LIMIT
 *                           may read it; PUSH/POP/STAGE_SIZE must not).
 */

static unsigned char staging[SYS_MAX_STAGING];
static size_t staged_bytes;
static size_t capacity = SYS_DEFAULT_STAGING;
static unsigned char *user_base;
static size_t user_size;
static int privileged;

void sys_init(unsigned char *base, size_t size)
{
    user_base = base;
    user_size = size;
    if (base == NULL || size == 0) {
        /* unregistered region: no user pointer will ever validate */
        user_base = NULL;
        user_size = 0;
    }
    staged_bytes = 0;
    capacity = SYS_DEFAULT_STAGING;
    privileged = 0;
}

void sys_env_set_privileged(int on)
{
    privileged = (on != 0);
}

/*
 * Validate that the whole range [addr, addr+len) of raw user addresses lies
 * inside the registered region. On success store the offset of addr relative
 * to user_base so all user-memory access goes through user_base (never through
 * the raw address itself). Never computes addr+len, so a wrapping a0+length is
 * caught as a fault. Returns 0 on failure, 1 on success.
 */
static int user_range_ok(unsigned long addr, size_t len, size_t *off_out)
{
    unsigned long base_addr;
    unsigned long delta;

    if (user_base == NULL || user_size == 0)
        return 0;
    base_addr = (unsigned long)(uintptr_t)user_base;
    if (addr < base_addr)
        return 0;
    delta = addr - base_addr;
    if (delta > (unsigned long)user_size)
        return 0; /* starts at or past the end of the region */
    if (len > user_size - (size_t)delta)
        return 0; /* range crosses the end of the region */
    *off_out = (size_t)delta;
    return 1;
}

/* Shared PUSH/POP length-field rules (contract 1, 2, 7):
 * bits above the low 32 must be zero, and length must be at least 1.
 * Returns the 32-bit length, or 0 if the length field is invalid. */
static size_t decode_length(long a1)
{
    unsigned long raw = (unsigned long)a1;

    if ((raw >> 32) != 0UL)
        return 0;
    return (size_t)(uint32_t)raw;
}

long sys_call(long number, long a0, long a1, long a2)
{
    size_t len;
    size_t off;

    (void)a0;
    (void)a1;
    (void)a2;

    switch (number) {
    case SYS_PUSH:
        len = decode_length(a1);
        if (len == 0)
            return -SYS_EINVAL;
        if (!user_range_ok((unsigned long)a0, len, &off))
            return -SYS_EFAULT;
        if (len > capacity - staged_bytes)
            return -SYS_ENOSPC; /* no partial copy: nothing touched yet */
        memcpy(staging + staged_bytes, user_base + off, len);
        staged_bytes += len;
        return (long)staged_bytes;

    case SYS_POP:
        len = decode_length(a1);
        if (len == 0)
            return -SYS_EINVAL;
        if (!user_range_ok((unsigned long)a0, len, &off))
            return -SYS_EFAULT;
        if (staged_bytes == 0)
            return 0; /* empty queue: successful no-op, like read() == 0 */
        if (len < staged_bytes) {
            memcpy(user_base + off, staging, len);
            memmove(staging, staging + len, staged_bytes - len);
            staged_bytes -= len;
            return (long)len;
        }
        /* len >= staged_bytes: drain the whole queue */
        memcpy(user_base + off, staging, staged_bytes);
        len = staged_bytes;
        staged_bytes = 0;
        return (long)len;

    case SYS_STAGE_SIZE:
        return (long)staged_bytes;

    case SYS_LIMIT:
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > (long)SYS_MAX_STAGING)
            return -SYS_EINVAL;
        if ((size_t)a0 < staged_bytes)
            return -SYS_EINVAL;
        capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
