#include "hc.h"

/*
 * Minimal DMA controller model. All state is held in fixed static tables:
 * no allocation, no threads, no I/O.
 *
 * Layout:
 *   - a 4-entry descriptor ring (producer: hc_submit, consumer: hc_run)
 *   - a 4-entry completion queue (producer: hc_run, consumer: hc_pop)
 *   - latched MMIO register state, a doorbell pending flag, an IRQ latch
 *     and a cumulative 8-bit done counter.
 */

struct hc_desc {
    uint32_t addr;
    uint32_t len;
};

struct hc_comp {
    uint32_t addr;
    uint32_t status;
};

static struct hc_desc hc_ring[HC_RING_SIZE];
static unsigned hc_ring_head;   /* next descriptor the device consumes */
static unsigned hc_ring_tail;   /* next slot the driver enqueues into */
static unsigned hc_ring_count;

static struct hc_comp hc_cq[HC_CQ_SIZE];
static unsigned hc_cq_head;     /* next completion hc_pop returns */
static unsigned hc_cq_tail;     /* next slot hc_run writes */
static unsigned hc_cq_count;

static uint32_t hc_ctrl;        /* latched CTRL bits (ENABLE / IRQ_EN) */
static uint32_t hc_done;        /* cumulative completions, 8-bit field */
static int hc_doorbell;         /* doorbell latched since last drain */
static int hc_irq;              /* completion interrupt latch */

static void hc_reset(void)
{
    hc_ring_head = 0;
    hc_ring_tail = 0;
    hc_ring_count = 0;
    hc_cq_head = 0;
    hc_cq_tail = 0;
    hc_cq_count = 0;
    hc_ctrl = 0;
    hc_done = 0;
    hc_doorbell = 0;
    hc_irq = 0;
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
        /* RESET is a write-only command: any write carrying it resets. */
        if (val & HC_CTRL_RESET) {
            hc_reset();
            return 0;
        }
        hc_ctrl = val & (HC_CTRL_ENABLE | HC_CTRL_IRQ_EN);
        return 0;

    case HC_STATUS:
    case HC_ERROR:
        /* Known but read-only registers. */
        return -HC_EINVAL;

    case HC_DOORBELL:
        /* Any value rings the bell; it is edge/level latched in software. */
        hc_doorbell = 1;
        return 0;

    case HC_IRQ:
        if (val & HC_IRQ_DONE)
            hc_irq = 0;
        return 0;

    default:
        /* Unknown offsets ignore writes. */
        return 0;
    }
}

uint32_t hc_mmio_read(uint32_t off)
{
    switch (off) {
    case HC_CTRL:
        return hc_ctrl;

    case HC_STATUS: {
        uint32_t status = (hc_ring_count != 0) ? HC_STATUS_BUSY : 0u;
        status |= (hc_done & 0xFFu) << HC_STATUS_DONE_SHIFT;
        return status;
    }

    case HC_DOORBELL:
        return 0;

    case HC_IRQ:
        return hc_irq ? HC_IRQ_DONE : 0u;

    case HC_ERROR:
        return 0;

    default:
        return 0;
    }
}

int hc_submit(uint32_t addr, uint32_t len)
{
    if (!(hc_ctrl & HC_CTRL_ENABLE))
        return -HC_EINVAL;

    /* [addr, addr+len) must lie inside [0, HC_WINDOW); len >= 1.
     * The subtraction form also rejects addr+len wraparound. */
    if (len == 0u || addr > HC_WINDOW || len > HC_WINDOW - addr)
        return -HC_EINVAL;

    if (hc_ring_count == HC_RING_SIZE)
        return -HC_EBUSY;

    hc_ring[hc_ring_tail].addr = addr;
    hc_ring[hc_ring_tail].len = len;
    hc_ring_tail = (hc_ring_tail + 1u) % HC_RING_SIZE;
    hc_ring_count++;
    return 0;
}

int hc_run(unsigned max)
{
    unsigned done = 0;

    if (max == 0u || !(hc_ctrl & HC_CTRL_ENABLE) || !hc_doorbell)
        return 0;

    while (done < max && hc_ring_count != 0u) {
        struct hc_desc d;

        /* A full completion queue stalls the device: descriptors stay in
         * the ring until the driver drains completions. */
        if (hc_cq_count == HC_CQ_SIZE)
            break;

        d = hc_ring[hc_ring_head];
        hc_ring_head = (hc_ring_head + 1u) % HC_RING_SIZE;
        hc_ring_count--;

        hc_cq[hc_cq_tail].addr = d.addr;
        hc_cq[hc_cq_tail].status = 0u;
        hc_cq_tail = (hc_cq_tail + 1u) % HC_CQ_SIZE;
        hc_cq_count++;

        hc_done++;
        if (hc_ctrl & HC_CTRL_IRQ_EN)
            hc_irq = 1;

        done++;
    }

    /* The doorbell stays latched while descriptors remain (e.g. CQ pressure
     * or a small `max`); it clears once the ring is fully drained. */
    if (hc_ring_count == 0u)
        hc_doorbell = 0;

    return (int)done;
}

int hc_pop(uint32_t *addr, uint32_t *status)
{
    if (addr == NULL || status == NULL)
        return -HC_EINVAL;

    if (hc_cq_count == 0u)
        return 0;

    *addr = hc_cq[hc_cq_head].addr;
    *status = hc_cq[hc_cq_head].status;
    hc_cq_head = (hc_cq_head + 1u) % HC_CQ_SIZE;
    hc_cq_count--;
    return 1;
}
