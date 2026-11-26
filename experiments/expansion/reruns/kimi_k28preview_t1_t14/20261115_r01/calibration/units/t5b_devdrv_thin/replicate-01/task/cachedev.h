#ifndef CACHEDEV_H
#define CACHEDEV_H

#include <stddef.h>

/*
 * Block cache and register interface in front of a simulated device.
 *
 * Model
 * -----
 * The caller owns the device's memory, the byte region [dev_mem, dev_mem+dev_size)
 * registered with cd_init, and plays the device: it may change that memory at any
 * time (a DMA write by the device).
 *
 * Guarantees of the cache path, for every byte inside the device:
 *   - if the driver has written that byte and not yet flushed, cd_read returns the
 *     value the driver last wrote to it;
 *   - otherwise cd_read returns the byte currently in device memory.
 * cd_write never changes device memory: device memory changes only when the driver
 * flushes, and cd_flush() returns the number of cache lines it wrote back.
 *
 * Device registers are architecturally 32 bits wide, and the hardware silently
 * truncates a wider value written to a register.
 *
 * Requests and callbacks
 * ----------------------
 * cd_flush() completes every request that was pending when the flush started, once
 * each, in submission order. A callback may call back into the driver; a request
 * submitted during a flush is completed by a later flush.
 */

#define CD_LINE_BYTES   64
#define CD_MAX_LINES    8
#define CD_MAX_REQUESTS 8

#define CD_REG_CTRL     0
#define CD_REG_STATUS   1
#define CD_REG_BLKCNT   2
#define CD_REG_BLKNO    3

/* Error codes (returned negated). */
#define CD_EINVAL 1
#define CD_EFAULT 2
#define CD_ENOSPC 3

typedef void (*cd_done_fn)(int request_id, void *arg);

/* Register the device memory and reset every cache line, register and request. */
void cd_init(unsigned char *dev_mem, size_t dev_size);

/* Cache path. off/len are byte ranges inside the device.
 * Negative return values are -CD_* error codes: a range that leaves the device,
 * or any call made while no device is registered, fails with -CD_EFAULT; a NULL
 * buffer fails with -CD_EINVAL; a write that cannot be cached fails with
 * -CD_ENOSPC and must leave the cache unchanged. */
long cd_read(unsigned long off, void *dst, unsigned long len);
long cd_write(unsigned long off, const void *src, unsigned long len);
long cd_flush(void);

/* Device registers. Each register holds 32 bits: cd_reg_write writes the low 32
 * bits of `value` into the register and returns 0 (the hardware discards the
 * rest). cd_reg_read returns the register's 32-bit value. */
long cd_reg_write(int reg, unsigned long value);
long cd_reg_read(int reg);

/* Requests: submit a completion callback. Returns a request id (>= 0), or -1 if
 * the request table is full or the callback is NULL. */
int cd_submit(cd_done_fn fn, void *arg);

/* Queries. cd_dirty_lines() returns the number of lines holding bytes the driver
 * has written and not yet flushed. */
int cd_dirty_lines(void);
int cd_pending_requests(void);

#endif /* CACHEDEV_H */
