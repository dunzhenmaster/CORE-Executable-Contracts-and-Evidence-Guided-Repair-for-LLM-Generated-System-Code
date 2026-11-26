#ifndef HC_H
#define HC_H

#include <stddef.h>
#include <stdint.h>

/*
 * Minimal DMA controller model: MMIO registers + a descriptor ring + a
 * completion queue (deterministic, no real hardware).
 *
 * The driver submits buffer ranges; the device does not touch buffer contents.
 * Submitting only enqueues a descriptor. The device processes descriptors when
 * the driver rings the doorbell and the driver calls hc_run() to advance it.
 *
 * Registers (MMIO offsets):
 *   0x00 CTRL      bit0 ENABLE, bit1 RESET (write 1 to reset), bit2 IRQ_EN
 *   0x04 STATUS    read-only: bit0 BUSY (ring non-empty), bits16..23 DONE count
 *   0x08 DOORBELL  write any value to notify; reads as 0
 *   0x0C IRQ       bit0 completion interrupt (write 1 to clear); reads back
 *   0x10 ERROR     read-only error latch (0 in this task)
 *
 * Errors are returned negated: -HC_EINVAL (bad argument/state), -HC_EBUSY
 * (ring full).
 */

#define HC_WINDOW 4096u
#define HC_RING_SIZE 4
#define HC_CQ_SIZE 4

#define HC_CTRL      0x00u
#define HC_STATUS    0x04u
#define HC_DOORBELL  0x08u
#define HC_IRQ       0x0Cu
#define HC_ERROR     0x10u

#define HC_CTRL_ENABLE 0x1u
#define HC_CTRL_RESET  0x2u
#define HC_CTRL_IRQ_EN 0x4u

#define HC_STATUS_BUSY 0x1u
#define HC_STATUS_DONE_SHIFT 16u

#define HC_IRQ_DONE 0x1u

#define HC_EINVAL 1
#define HC_EBUSY  2

/* Reset the controller: disabled, empty ring/CQ, no pending doorbell. */
int hc_init(void);

/* MMIO access. Unknown offsets read as 0 and ignore writes. Returns 0, or a
 * negative -HC_* code for an invalid write. */
int hc_mmio_write(uint32_t off, uint32_t val);
uint32_t hc_mmio_read(uint32_t off);

/* Enqueue one descriptor (addr, len) in the ring. The bytes [addr, addr+len)
 * must lie inside [0, HC_WINDOW); len must be at least 1. */
int hc_submit(uint32_t addr, uint32_t len);

/* Advance the device by at most `max` completions. Returns the number of
 * descriptors completed (>= 0), or a negative -HC_* code. */
int hc_run(unsigned max);

/* Pop one completion. Returns 1 and fills addr/status, 0 when empty, or a
 * negative -HC_* code for a null argument. */
int hc_pop(uint32_t *addr, uint32_t *status);

#endif /* HC_H */
