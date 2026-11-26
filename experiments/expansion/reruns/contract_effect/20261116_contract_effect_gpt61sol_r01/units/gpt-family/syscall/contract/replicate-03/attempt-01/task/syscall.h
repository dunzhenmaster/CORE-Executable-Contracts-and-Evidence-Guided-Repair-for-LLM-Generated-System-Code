#ifndef SYSCALL_H
#define SYSCALL_H

#include <stddef.h>

/*
 * Simulated syscall layer over an explicit user address space.
 *
 * Model
 * -----
 * The caller owns one contiguous user memory region and registers it with
 * sys_init(). User pointers travel through the ABI as raw addresses: an address
 * is a user pointer only if the whole range it designates lies inside the
 * registered region. The kernel side keeps one staging buffer of
 * SYS_DEFAULT_STAGING bytes that sys_init() resets.
 *
 * ABI
 * ---
 * sys_call(number, a0, a1, a2) is the single entry point. Every argument word is
 * a 64-bit value (the `long` type on this platform). Call numbers and arguments:
 *
 *   SYS_PUSH       a0 = user pointer, a1 = length field.
 *                  Append `length` bytes of user memory to the staging buffer.
 *                  Returns the staged size after the call.
 *   SYS_POP        a0 = user pointer, a1 = length field.
 *                  Remove up to `length` bytes from the staging buffer and copy
 *                  them to user memory. Returns the number of bytes copied.
 *   SYS_STAGE_SIZE no arguments.
 *                  Returns the number of staged bytes.
 *   SYS_LIMIT      a0 = new staging capacity.
 *                  Only allowed while the simulated privilege state is on
 *                  (see sys_env_set_privileged). Returns 0.
 *
 * The length field of SYS_PUSH and SYS_POP is a 32-bit unsigned value carried in
 * the low half of that register; it must be at least 1, the upper half is
 * reserved and must be zero, and a call whose length register violates either
 * rule fails with -SYS_EINVAL.
 *
 * The staging buffer is a byte queue: SYS_PUSH appends at the tail and SYS_POP
 * takes bytes from the head (first in, first out).
 *
 * SYS_LIMIT takes the new staging capacity, which must be at least 1 and at most
 * SYS_MAX_STAGING.
 *
 * Return convention: a non-negative value is the result of the call; a negative
 * value is the negated error code (-SYS_EINVAL, -SYS_EFAULT, -SYS_ENOSPC,
 * -SYS_EPERM).
 */

#define SYS_PUSH          1
#define SYS_POP           2
#define SYS_STAGE_SIZE    3
#define SYS_LIMIT         4

#define SYS_EINVAL        1     /* -SYS_EINVAL: invalid argument          */
#define SYS_EFAULT        2     /* -SYS_EFAULT: user pointer not usable   */
#define SYS_ENOSPC        3     /* -SYS_ENOSPC: staging space exhausted   */
#define SYS_EPERM         4     /* -SYS_EPERM:  operation not permitted   */

#define SYS_MAX_STAGING     4096
#define SYS_DEFAULT_STAGING 128

/* Register the user memory region and reset the staging state. Called once
 * before any other function. */
void sys_init(unsigned char *user_base, size_t user_size);

/* Emulate the ambient CPU privilege state. This is part of the simulated
 * environment, not of the syscall ABI. */
void sys_env_set_privileged(int on);

/* The single syscall entry point (see the ABI section above). */
long sys_call(long number, long a0, long a1, long a2);

#endif /* SYSCALL_H */
