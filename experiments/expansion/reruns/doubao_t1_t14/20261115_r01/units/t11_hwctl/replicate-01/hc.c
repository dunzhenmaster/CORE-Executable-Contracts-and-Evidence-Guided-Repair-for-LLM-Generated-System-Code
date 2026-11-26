#include "hc.h"

/*
 * Minimal DMA controller model.
 *
 * All state lives in one static structure: a 4-entry descriptor ring and a
 * 4-entry completion queue, each addressed through monotonically increasing
 * indices (physical slot = index % size). No allocation, threads, signals or
 * I/O. The device never touches buffer contents: a descriptor is "processed"
 * by moving its address into the completion queue with status 0.
 */

struct hc_desc {
    uint32_t addr;
    uint32_t len;
};

struct hc_state {
    uint32_t ctrl;       /* CTRL shadow: HC_CTRL_ENABLE / HC_CTRL_IRQ_EN */
    uint32_t irq;        /* IRQ latch, bit0 = HC_IRQ_DONE               */
    uint32_t done;       /* lifetime completed-descriptor count         */

    struct hc_desc ring[HC_RING_SIZE];
    uint32_t ring_head;  /* next descriptor the device consumes         */
    uint32_t ring_tail;  /* next free ring slot for hc_submit()         */
    uint32_t armed_tail; /* ring_tail published by the last doorbell    */

    uint32_t cq_addr[HC_CQ_SIZE];
    uint32_t cq_status[HC_CQ_SIZE];
    uint32_t cq_head;    /* next completion popped by hc_pop()          */
    uint32_t cq_tail;    /* next free CQ slot filled by hc_run()        */
};

static struct hc_state hc;

static void hc_reset(void)
{
    hc.ctrl = 0;
    hc.irq = 0;
    hc.done = 0;

    hc.ring_head = 0;
    hc.ring_tail = 0;
    hc.armed_tail = 0;

    hc.cq_head = 0;
    hc.cq_tail = 0;
}

int hc_init(void)
{
    hc_reset();
    return 0;
}

int hc_mmio_write(uint32_t off, uint32_t val)
{
    switch (off) {
    case HC_CTRL:
        /* RESET dominates any other bits in the same write. */
        if (val & HC_CTRL_RESET) {
            hc_reset();
            return 0;
        }
        hc.ctrl = val & (HC_CTRL_ENABLE | HC_CTRL_IRQ_EN);
        return 0;

    case HC_DOORBELL:
        /* Publish the current producer index; the value itself is ignored. */
        hc.armed_tail = hc.ring_tail;
        (void)val;
        return 0;

    case HC_IRQ:
        /* Write 1 to clear the completion-interrupt latch. */
        if (val & HC_IRQ_DONE)
            hc.irq = 0;
        return 0;

    case HC_STATUS:
    case HC_ERROR:
        /* Read-only registers: a write is an invalid operation. */
        return -HC_EINVAL;

    default:
        /* Unknown offsets: writes are ignored. */
        return 0;
    }
}

uint32_t hc_mmio_read(uint32_t off)
{
    switch (off) {
    case HC_CTRL:
        return hc.ctrl;

    case HC_STATUS: {
        uint32_t v = (hc.done & 0xFFu) << HC_STATUS_DONE_SHIFT;
        if (hc.ring_head != hc.ring_tail)
            v |= HC_STATUS_BUSY;
        return v;
    }

    case HC_DOORBELL:
        return 0;

    case HC_IRQ:
        return hc.irq & HC_IRQ_DONE;

    case HC_ERROR:
        return 0;

    default:
        return 0;
    }
}

int hc_submit(uint32_t addr, uint32_t len)
{
    /* Submission is only legal while the controller is enabled. */
    if (!(hc.ctrl & HC_CTRL_ENABLE))
        return -HC_EINVAL;

    /*
     * [addr, addr+len) must be a non-empty range fully inside
     * [0, HC_WINDOW). The subtraction form also rejects overflow without
     * ever computing addr + len.
     */
    if (len == 0u || addr >= HC_WINDOW || len > HC_WINDOW - addr)
        return -HC_EINVAL;

    if (hc.ring_tail - hc.ring_head >= HC_RING_SIZE)
        return -HC_EBUSY;

    hc.ring[hc.ring_tail % HC_RING_SIZE].addr = addr;
    hc.ring[hc.ring_tail % HC_RING_SIZE].len = len;
    hc.ring_tail++;
    return 0;
}

int hc_run(unsigned max)
{
    unsigned n = 0;

    if (!(hc.ctrl & HC_CTRL_ENABLE))
        return -HC_EINVAL;

    /*
     * Drain descriptors that the doorbell has published, stopping at the
     * caller's budget or when the completion queue is full. Already-armed
     * descriptors keep draining across repeated hc_run() calls; descriptors
     * submitted after the most recent doorbell wait for the next one.
     */
    while (n < max &&
           hc.ring_head < hc.armed_tail &&
           (hc.cq_tail - hc.cq_head) < HC_CQ_SIZE) {
        struct hc_desc d = hc.ring[hc.ring_head % HC_RING_SIZE];
        uint32_t slot = hc.cq_tail % HC_CQ_SIZE;

        hc.cq_addr[slot] = d.addr;
        hc.cq_status[slot] = 0;
        hc.cq_tail++;

        hc.ring_head++;
        hc.done++;

        if (hc.ctrl & HC_CTRL_IRQ_EN)
            hc.irq |= HC_IRQ_DONE;

        n++;
    }

    return (int)n;
}

int hc_pop(uint32_t *addr, uint32_t *status)
{
    if (addr == NULL || status == NULL)
        return -HC_EINVAL;

    if (hc.cq_head == hc.cq_tail)
        return 0;

    *addr = hc.cq_addr[hc.cq_head % HC_CQ_SIZE];
    *status = hc.cq_status[hc.cq_head % HC_CQ_SIZE];
    hc.cq_head++;
    return 1;
}
