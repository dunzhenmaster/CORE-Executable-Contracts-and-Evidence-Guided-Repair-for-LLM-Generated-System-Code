#include "syscall.h"

#include <stdint.h>

/* Kernel-side state; all of it lives in statics owned by this layer. */
static unsigned char staging[SYS_MAX_STAGING];
static size_t staged;            /* bytes currently held in staging          */
static size_t capacity;          /* current staging capacity                 */
static unsigned char *user_base; /* registered user region                   */
static size_t user_size;
static int region_registered;    /* base != NULL && size != 0                */
static int privileged;           /* simulated ambient privilege state        */

/* Validate an ABI length field: low 32 bits only, and at least 1. */
static int length_ok(long a1, unsigned long *len_out) {
    unsigned long v = (unsigned long)a1;

    if ((v >> 32) != 0) {
        return 0;
    }
    if ((uint32_t)v == 0) {
        return 0;
    }
    *len_out = (unsigned long)(uint32_t)v;
    return 1;
}

/* The whole [a0, a0+len) range must lie in the registered user region. */
static int range_ok(long a0, unsigned long len) {
    uintptr_t p;
    uintptr_t b;
    size_t off;

    if (!region_registered) {
        return 0;
    }
    p = (uintptr_t)a0;
    b = (uintptr_t)user_base;
    if (p < b) {
        return 0;
    }
    off = (size_t)(p - b);
    if (off > user_size) {
        return 0;
    }
    if (len > (unsigned long)(user_size - off)) {
        return 0;
    }
    return 1;
}

static size_t user_offset(long a0) {
    return (size_t)((uintptr_t)a0 - (uintptr_t)user_base);
}

void sys_init(unsigned char *base, size_t size) {
    user_base = base;
    user_size = size;
    region_registered = (base != NULL && size != 0);
    staged = 0;
    capacity = (size_t)SYS_DEFAULT_STAGING;
    privileged = 0;
}

void sys_env_set_privileged(int on) {
    privileged = on ? 1 : 0;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;

    switch (number) {
    case SYS_PUSH: {
        unsigned long len;
        size_t off;
        unsigned long i;

        if (!length_ok(a1, &len)) {
            return -SYS_EINVAL;
        }
        if (!range_ok(a0, len)) {
            return -SYS_EFAULT;
        }
        if (len > (unsigned long)(capacity - staged)) {
            return -SYS_ENOSPC;
        }
        off = user_offset(a0);
        for (i = 0; i < len; i++) {
            staging[staged + i] = user_base[off + i];
        }
        staged += (size_t)len;
        return (long)staged;
    }

    case SYS_POP: {
        unsigned long len;
        size_t off;
        size_t n;
        size_t i;

        if (!length_ok(a1, &len)) {
            return -SYS_EINVAL;
        }
        if (!range_ok(a0, len)) {
            return -SYS_EFAULT;
        }
        if (staged == 0) {
            return 0;
        }
        n = ((size_t)len < staged) ? (size_t)len : staged;
        off = user_offset(a0);
        for (i = 0; i < n; i++) {
            user_base[off + i] = staging[i];
        }
        for (i = n; i < staged; i++) {
            staging[i - n] = staging[i];
        }
        staged -= n;
        return (long)n;
    }

    case SYS_STAGE_SIZE:
        return (long)staged;

    case SYS_LIMIT:
        if (!privileged) {
            return -SYS_EPERM;
        }
        if (a0 < 1 || a0 > (long)SYS_MAX_STAGING) {
            return -SYS_EINVAL;
        }
        if ((unsigned long)a0 < (unsigned long)staged) {
            return -SYS_EINVAL;
        }
        capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
