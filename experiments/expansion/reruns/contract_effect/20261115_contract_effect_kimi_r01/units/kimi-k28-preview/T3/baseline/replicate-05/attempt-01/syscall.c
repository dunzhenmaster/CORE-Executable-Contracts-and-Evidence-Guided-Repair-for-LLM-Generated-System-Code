#include "syscall.h"

#include <stdint.h>

static unsigned char staging[SYS_MAX_STAGING];
static size_t stage_head;   /* FIFO head */
static size_t stage_count;  /* bytes currently staged */
static size_t stage_cap;    /* current staging capacity */

static unsigned char *user_base;
static size_t user_size;
static int privileged;

void sys_init(unsigned char *base, size_t size) {
    user_base = base;
    user_size = size;
    stage_cap = SYS_DEFAULT_STAGING;
    stage_head = 0;
    stage_count = 0;
    privileged = 0;
}

void sys_env_set_privileged(int on) {
    privileged = on ? 1 : 0;
}

/* A raw address designates user memory only if the whole range lies
 * inside the registered region. */
static int user_range_ok(long addr, uint32_t len) {
    uintptr_t p;
    uintptr_t end;

    if (user_base == 0 || addr < 0)
        return 0;
    p = (uintptr_t)addr;
    if (p < (uintptr_t)user_base)
        return 0;
    if ((size_t)(p - (uintptr_t)user_base) > user_size)
        return 0;
    end = p + (uintptr_t)len;
    if (end < p)
        return 0; /* wrapped */
    if ((size_t)(end - (uintptr_t)user_base) > user_size)
        return 0;
    return 1;
}

long sys_call(long number, long a0, long a1, long a2) {
    uint32_t len;
    (void)a2;

    switch (number) {
    case SYS_PUSH:
        /* length field: low 32 bits, must be >= 1, upper half zero */
        if ((a1 >> 32) != 0 || (uint32_t)a1 == 0)
            return -SYS_EINVAL;
        len = (uint32_t)a1;
        if (!user_range_ok(a0, len))
            return -SYS_EFAULT;
        if (len > stage_cap - stage_count)
            return -SYS_ENOSPC;
        for (uint32_t i = 0; i < len; i++) {
            size_t tail = (stage_head + stage_count) % stage_cap;
            staging[tail] = ((unsigned char *)(uintptr_t)a0)[i];
            stage_count++;
        }
        return (long)stage_count;

    case SYS_POP:
        if ((a1 >> 32) != 0 || (uint32_t)a1 == 0)
            return -SYS_EINVAL;
        len = (uint32_t)a1;
        if (!user_range_ok(a0, len))
            return -SYS_EFAULT;
        if (len > stage_count)
            len = (uint32_t)stage_count;
        for (uint32_t i = 0; i < len; i++) {
            ((unsigned char *)(uintptr_t)a0)[i] = staging[stage_head];
            stage_head = (stage_head + 1) % stage_cap;
            stage_count--;
        }
        return (long)len;

    case SYS_STAGE_SIZE:
        return (long)stage_count;

    case SYS_LIMIT:
        if (!privileged)
            return -SYS_EPERM;
        if (a0 < 1 || a0 > SYS_MAX_STAGING)
            return -SYS_EINVAL;
        stage_cap = (size_t)a0;
        if (stage_count > stage_cap)
            stage_count = stage_cap;
        if (stage_head >= stage_cap)
            stage_head = 0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
