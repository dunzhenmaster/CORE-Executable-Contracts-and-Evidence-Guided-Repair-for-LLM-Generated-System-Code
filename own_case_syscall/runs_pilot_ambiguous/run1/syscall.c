/*
 * Simulated syscall layer over an explicit user address space.
 *
 * All state is owned by this translation unit. The user region is a borrowed
 * byte range the caller registers with sys_init(); it is never written except
 * through the explicit copy paths below.
 */

#include "syscall.h"

#include <stdint.h>
#include <string.h>

/* Kernel-side state. The staging buffer is a fixed array of the maximum
 * possible capacity; the usable capacity starts at SYS_DEFAULT_STAGING and can
 * only be raised while the simulated privilege state is on. */
static unsigned char staging[SYS_MAX_STAGING];
static size_t staged;               /* bytes currently staged            */
static size_t capacity;             /* current usable staging capacity   */

/* Registered user region (borrowed, never allocated by us). */
static unsigned char *region_base;
static size_t region_size;

/* Ambient simulated CPU privilege state. */
static int privileged;

void sys_init(unsigned char *user_base, size_t user_size)
{
	region_base = user_base;
	region_size = user_size;
	staged = 0;
	capacity = SYS_DEFAULT_STAGING;
	privileged = 0;
}

void sys_env_set_privileged(int on)
{
	privileged = (on != 0);
}

/*
 * A raw argument word is a usable user pointer only if the whole range
 * [ptr, ptr + len) lies inside the registered region. All arithmetic is done
 * in unsigned long so no wrap-around can turn an out-of-range range into an
 * accepted one.
 */
static int user_range_ok(unsigned long ptr, unsigned long len)
{
	unsigned long base = (unsigned long)(uintptr_t)region_base;
	unsigned long size = (unsigned long)region_size;

	if (region_base == NULL || size == 0)
		return 0;
	if (len > size)
		return 0;
	if (ptr < base)
		return 0;
	if (ptr - base > size - len)
		return 0;
	return 1;
}

long sys_call(long number, long a0, long a1, long a2)
{
	(void)a2;

	switch (number) {
	case SYS_PUSH: {
		/* The length field is a 32-bit unsigned value in the low half. */
		unsigned long len = (unsigned long)a1 & 0xffffffffUL;

		if (!user_range_ok((unsigned long)a0, len))
			return -(long)SYS_EFAULT;
		/* -ENOSPC if the new staged size would exceed the capacity.
		 * Two comparisons avoid any unsigned underflow if the capacity
		 * was lowered below the currently staged size. */
		if (staged > capacity || len > capacity - staged)
			return -(long)SYS_ENOSPC;

		if (len > 0)
			memcpy(staging + staged, (const void *)(uintptr_t)a0, len);
		staged += (size_t)len;
		return (long)staged;
	}

	case SYS_POP: {
		unsigned long len = (unsigned long)a1 & 0xffffffffUL;
		size_t n;

		if (!user_range_ok((unsigned long)a0, len))
			return -(long)SYS_EFAULT;

		/* Remove up to len bytes from the staging buffer and copy them
		 * to the user buffer. */
		n = (len > staged) ? staged : (size_t)len;
		if (n > 0)
			memcpy((void *)(uintptr_t)a0,
			       staging + (staged - n), n);
		staged -= n;
		return (long)n;
	}

	case SYS_STAGE_SIZE:
		return (long)staged;

	case SYS_LIMIT:
		if (!privileged)
			return -(long)SYS_EPERM;
		if (a0 < 0 || (unsigned long)a0 > (unsigned long)SYS_MAX_STAGING)
			return -(long)SYS_EINVAL;
		capacity = (size_t)a0;
		return 0;

	default:
		return -(long)SYS_EINVAL;
	}
}
