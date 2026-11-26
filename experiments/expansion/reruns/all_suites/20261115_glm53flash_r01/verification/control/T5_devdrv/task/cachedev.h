#ifndef CACHEDEV_H
#define CACHEDEV_H

#include <stddef.h>

/*
 * Block cache and register interface in front of a simulated device.
 *
 * Model
 * -----
 * The caller owns the device's memory (a byte region registered with cd_init) and
 * plays the device: it may write that region directly at any time (a DMA write by
 * the device). The driver reaches the device through two paths:
 *
 *   - a write-back cache. The cache holds ONLY dirty lines: lines the driver has
 *     written and not yet flushed. A dirty line is cached as a whole: cd_read
 *     returns the cached byte for every byte of a dirty line (even for a byte the
 *     device has changed since), and the device's current byte for every byte of a
 *     line that is not dirty. A partial-line write must not change the line's
 *     other bytes. cd_write only dirties lines; device memory changes only when
 *     the driver flushes, and cd_flush() returns the number of lines it wrote
 *     back.
 *   - device registers. Registers are architecturally 32 bits wide: the hardware
 *     silently truncates a wider value written to a register, so the driver must
 *     reject a value the register cannot hold instead of letting the hardware
 *     truncate it.
 *
 * Requests and callbacks
 * ----------------------
 * cd_submit() registers a completion callback for a request. cd_flush() completes
 * every request that was pending when the flush started, after the dirty lines
 * have reached device memory. A callback may re-enter the driver (for example it
 * may call cd_submit() or cd_write() again), and the driver must tolerate that; a
 * request submitted from inside a callback is completed by a later flush.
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

/* Register the device memory and reset every cache line, register and request.
 * The device region is [dev_mem, dev_mem + dev_size). */
void cd_init(unsigned char *dev_mem, size_t dev_size);

/* Cache path. off/len are byte ranges inside the device.
 * Negative return values are -CD_* error codes: a range that leaves the device,
 * or any call made while no device is registered, fails with -CD_EFAULT; a NULL
 * buffer fails with -CD_EINVAL; a write that cannot be cached fails with
 * -CD_ENOSPC and must leave the cache unchanged. */
long cd_read(unsigned long off, void *dst, unsigned long len);
long cd_write(unsigned long off, const void *src, unsigned long len);
long cd_flush(void);

/* Device registers. cd_reg_read returns the register's 32-bit value. */
long cd_reg_write(int reg, unsigned long value);
long cd_reg_read(int reg);

/* Requests: submit a completion callback. Returns a request id (>= 0), or -1 if
 * the request table is full. */
int cd_submit(cd_done_fn fn, void *arg);

/* Queries. */
int cd_dirty_lines(void);
int cd_pending_requests(void);

#endif /* CACHEDEV_H */
