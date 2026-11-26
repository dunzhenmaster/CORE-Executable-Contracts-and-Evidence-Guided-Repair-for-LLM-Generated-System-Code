#include "syscall.h"

#include <stdint.h>

/*
 * Simulated syscall layer.
 *
 * Kernel side state (all static, owned by this module):
 *   - one staging queue implemented as a fixed ring of SYS_MAX_STAGING bytes;
 *   - a caller-visible capacity that SYS_LIMIT may move between 1 and
 *     SYS_MAX_STAGING. The physical ring layout never depends on the capacity,
 *     so resizing the queue preserves the bytes already staged;
 *   - the registered user address space;
 *   - the emulated ambient privilege flag (environment state, not ABI state,
 *     so it survives sys_init(), which only resets the staging state).
 */

static unsigned char stage_ring[SYS_MAX_STAGING];
static size_t stage_head;                  /* physical index of oldest byte */
static size_t stage_count;                 /* bytes currently queued */
static size_t stage_capacity = SYS_DEFAULT_STAGING;

static unsigned char *user_base;
static size_t user_size;

static int env_privileged;

void sys_init(unsigned char *base, size_t size) {
    user_base = base;
    user_size = size;

    stage_head = 0;
    stage_count = 0;
    stage_capacity = SYS_DEFAULT_STAGING;
}

void sys_env_set_privileged(int on) {
    env_privileged = (on != 0);
}

/*
 * Is the byte range [addr, addr + len) fully inside the registered region?
 * len is always >= 1 at the call sites. All arithmetic is unsigned so a
 * negative or garbage address cannot slip through by wrapping.
 */
static int range_in_region(unsigned long addr, size_t len) {
    unsigned long base = (unsigned long)(uintptr_t)user_base;
    unsigned long limit = base + (unsigned long)user_size;
    unsigned long end = addr + (unsigned long)len;

    if (end < addr) return 0;   /* range wraps around the address space */
    if (limit < base) return 0; /* degenerate region: treat as empty */
    if (addr < base) return 0;
    if (end > limit) return 0;
    return 1;
}

/* Append len bytes from user memory at the tail of the staging queue.
 * Returns the staged size after the call. All-or-nothing: if the queue cannot
 * take the whole run, nothing is appended. */
static long do_push(unsigned long addr, size_t len) {
    unsigned long base = (unsigned long)(uintptr_t)user_base;
    size_t tail;

    if (!range_in_region(addr, len)) return -SYS_EFAULT;
    if (stage_count + len > stage_capacity) return -SYS_ENOSPC;

    tail = (stage_head + stage_count) % SYS_MAX_STAGING;
    for (size_t i = 0; i < len; i++) {
        stage_ring[tail] = user_base[(addr - base) + i];
        tail = (tail + 1) % SYS_MAX_STAGING;
    }
    stage_count += len;
    return (long)stage_count;
}

/* Remove up to len bytes from the head of the staging queue into user memory.
 * Returns the number of bytes actually copied (the requested range in user
 * memory must still be valid even if fewer bytes are staged). */
static long do_pop(unsigned long addr, size_t len) {
    unsigned long base = (unsigned long)(uintptr_t)user_base;
    unsigned char *dst = user_base + (addr - base);
    size_t n = (len < stage_count) ? len : stage_count;

    if (!range_in_region(addr, len)) return -SYS_EFAULT;

    for (size_t i = 0; i < n; i++) {
        dst[i] = stage_ring[(stage_head + i) % SYS_MAX_STAGING];
    }
    stage_head = (stage_head + n) % SYS_MAX_STAGING;
    stage_count -= n;
    return (long)n;
}

long sys_call(long number, long a0, long a1, long a2) {
    (void)a2;

    switch (number) {
    case SYS_PUSH:
    case SYS_POP:
        /* The length field is a 32-bit unsigned value carried in the low half
         * of the register: it must be at least 1 and the upper half must be
         * zero. */
        if (a1 < 1 || (unsigned long)a1 > 0xFFFFFFFFul) return -SYS_EINVAL;
        if (number == SYS_PUSH) return do_push((unsigned long)a0, (size_t)a1);
        return do_pop((unsigned long)a0, (size_t)a1);

    case SYS_STAGE_SIZE:
        return (long)stage_count;

    case SYS_LIMIT:
        if (!env_privileged) return -SYS_EPERM;
        if (a0 < 1 || (unsigned long)a0 > (unsigned long)SYS_MAX_STAGING) {
            return -SYS_EINVAL;
        }
        stage_capacity = (size_t)a0;
        return 0;

    default:
        return -SYS_EINVAL;
    }
}
