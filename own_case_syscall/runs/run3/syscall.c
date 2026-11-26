/*
 * Simulated syscall layer over an explicit user address space.
 *
 * All state lives in statics owned by this translation unit: a fixed-size
 * staging area (SYS_MAX_STAGING bytes, no allocator), a head-relative byte
 * queue implemented as a compacting buffer (bytes always occupy s_stage[0..n)),
 * the registered user region bounds, the current staging capacity and the
 * simulated privilege flag.
 *
 * User pointers arrive as raw words; a range is usable only when it lies wholly
 * inside the registered region (checked additively so pointer+length overflow
 * can never wrap).
 */

#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* --- layer-owned state ---------------------------------------------------- */

static unsigned char s_stage[SYS_MAX_STAGING];   /* the staging buffer         */
static size_t        s_stage_len;                /* valid bytes, at [0..len)   */
static size_t        s_stage_cap;                /* current capacity, <= MAX   */

static unsigned char *s_user_base;               /* registered user region     */
static size_t         s_user_size;

static int s_privileged;                         /* simulated ambient priv     */

/* --- helpers -------------------------------------------------------------- */

/*
 * Is the byte range [addr, addr+len) entirely inside the registered region?
 * Written without ever computing addr+len so that a huge length or a wildly
 * out-of-range address cannot wrap around into a false "valid".
 */
static int user_range_ok(unsigned long addr, size_t len) {
    unsigned long base, off;

    if (s_user_base == NULL) {
        return 0;
    }
    base = (unsigned long)(uintptr_t)s_user_base;
    if (addr < base) {
        return 0;
    }
    off = addr - base;
    if (off > (unsigned long)s_user_size) {
        return 0;
    }
    if ((unsigned long)len > (unsigned long)s_user_size - off) {
        return 0;
    }
    return 1;
}

/*
 * Decode the length field: a 32-bit unsigned value in the low half, upper half
 * reserved and required to be zero.
 */
static int decode_length(long a1, size_t *out) {
    unsigned long raw = (unsigned long)a1;

    if ((raw >> 32) != 0) {
        return -1;                     /* -SYS_EINVAL */
    }
    *out = (size_t)(raw & 0xFFFFFFFFUL);
    return 0;
}

/* --- public API ----------------------------------------------------------- */

void sys_init(unsigned char *user_base, size_t user_size) {
    s_user_base  = user_base;
    s_user_size  = user_size;
    s_stage_len  = 0;
    s_stage_cap  = (size_t)SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on) {
    s_privileged = (on != 0);
}

long sys_call(long number, long a0, long a1, long a2) {
    size_t len;

    (void)a2;

    switch (number) {

    case SYS_STAGE_SIZE:
        return (long)s_stage_len;

    case SYS_PUSH: {
        unsigned char *dst;

        if (decode_length(a1, &len) != 0) {
            return -SYS_EINVAL;
        }
        if (!user_range_ok((unsigned long)(uintptr_t)a0, len)) {
            return -SYS_EFAULT;
        }
        if (len == 0) {
            return (long)s_stage_len;          /* nothing to stage          */
        }
        /* Capacity check before any copy, so a rejected PUSH is atomic. */
        if (len > s_stage_cap || s_stage_len > s_stage_cap - len) {
            return -SYS_ENOSPC;
        }
        dst = s_stage + s_stage_len;
        memcpy(dst, (const void *)(uintptr_t)a0, len);
        s_stage_len += len;
        return (long)s_stage_len;
    }

    case SYS_POP: {
        size_t n;
        unsigned char *src;

        if (decode_length(a1, &len) != 0) {
            return -SYS_EINVAL;
        }
        n = (len < s_stage_len) ? len : s_stage_len;   /* pop at most staged */
        /* The destination only has to hold the bytes actually copied. */
        if (!user_range_ok((unsigned long)(uintptr_t)a0, n)) {
            return -SYS_EFAULT;
        }
        if (n == 0) {
            return 0;
        }
        memcpy((void *)(uintptr_t)a0, s_stage, n);
        src = s_stage + n;
        memmove(s_stage, src, s_stage_len - n);        /* compact the head   */
        s_stage_len -= n;
        return (long)n;
    }

    case SYS_LIMIT:
        if (!s_privileged) {
            return -SYS_EPERM;
        }
        if (a0 <= 0 || (unsigned long)a0 > (unsigned long)SYS_MAX_STAGING) {
            return -SYS_EINVAL;
        }
        s_stage_cap = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
