#include "hc.h"

/* Minimal DMA controller model.
 *
 * State is kept entirely in fixed static tables: a 4-entry descriptor ring,
 * a 4-entry completion queue and a handful of MMIO registers.  No allocation,
 * no threads, no host I/O.
 */

typedef struct {
    uint32_t addr;
    uint32_t len;
} hc_desc;

typedef struct {
    uint32_t addr;
    uint32_t status;
} hc_cqe;

static uint32_t hc_ctrl;
static uint32_t hc_irq;
static uint32_t hc_done_count;
static int hc_doorbell_pending;

static hc_desc hc_ring[HC_RING_SIZE];
static unsigned hc_ring_head;
static unsigned hc_ring_tail;
static unsigned hc_ring_count;

static hc_cqe hc_cq[HC_CQ_SIZE];
static unsigned hc_cq_head;
static unsigned hc_cq_tail;
static unsigned hc_cq_count;

static void hc_reset_state(void)
{
    hc_ctrl = 0u;
    hc_irq = 0u;
    hc_done_count = 0u;
    hc_doorbell_pending = 0;

    hc_ring_head = 0u;
    hc_ring_tail = 0u;
    hc_ring_count = 0u;

    hc_cq_head = 0u;
    hc_cq_tail = 0u;
    hc_cq_count = 0u;
}

int hc_init(void)
{
    hc_reset_state();
    return 0;
}

int hc_mmio_write(uint32_t off, uint32_t val)
{
    switch (off) {
    case HC_CTRL:
        if ((val & HC_CTRL_RESET) != 0u) {
            /* Write-1-to-reset; reset dominates the rest of the write. */
            hc_reset_state();
        } else {
            hc_ctrl = val & (HC_CTRL_ENABLE | HC_CTRL_IRQ_EN);
        }
        return 0;

    case HC_STATUS:
    case HC_ERROR:
        /* Read-only registers. */
        return -HC_EINVAL;

    case HC_DOORBELL:
        /* Any write latches a doorbell notification; reads always return 0. */
        hc_doorbell_pending = 1;
        return 0;

    case HC_IRQ:
        if ((val & HC_IRQ_DONE) != 0u) {
            hc_irq &= ~HC_IRQ_DONE;
        }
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
        uint32_t status = 0u;
        if (hc_ring_count != 0u) {
            status |= HC_STATUS_BUSY;
        }
        status |= (hc_done_count & 0xFFu) << HC_STATUS_DONE_SHIFT;
        return status;
    }

    case HC_DOORBELL:
        return 0u;

    case HC_IRQ:
        return hc_irq & HC_IRQ_DONE;

    case HC_ERROR:
        return 0u;

    default:
        return 0u;
    }
}

int hc_submit(uint32_t addr, uint32_t len)
{
    if ((hc_ctrl & HC_CTRL_ENABLE) == 0u) {
        return -HC_EINVAL;
    }
    if (len == 0u) {
        return -HC_EINVAL;
    }
    if (addr >= HC_WINDOW) {
        return -HC_EINVAL;
    }
    if (len > HC_WINDOW - addr) {
        /* Covers wrap-around/overflow as well as a range past the window. */
        return -HC_EINVAL;
    }
    if (hc_ring_count >= (unsigned)HC_RING_SIZE) {
        return -HC_EBUSY;
    }

    hc_ring[hc_ring_tail].addr = addr;
    hc_ring[hc_ring_tail].len = len;
    hc_ring_tail = (hc_ring_tail + 1u) % (unsigned)HC_RING_SIZE;
    hc_ring_count++;

    return 0;
}

int hc_run(unsigned max)
{
    unsigned completed = 0u;

    if ((hc_ctrl & HC_CTRL_ENABLE) == 0u) {
        return -HC_EINVAL;
    }
    if (hc_doorbell_pending == 0) {
        return 0;
    }

    /* Complete up to max descriptors, but only while the ring has work and
     * the completion queue has room.  A descriptor stays queued until its
     * completion can be recorded. */
    while (completed < max &&
           hc_ring_count != 0u &&
           hc_cq_count < (unsigned)HC_CQ_SIZE) {
        hc_desc d = hc_ring[hc_ring_head];

        hc_ring_head = (hc_ring_head + 1u) % (unsigned)HC_RING_SIZE;
        hc_ring_count--;

        hc_cq[hc_cq_tail].addr = d.addr;
        hc_cq[hc_cq_tail].status = 0u;
        hc_cq_tail = (hc_cq_tail + 1u) % (unsigned)HC_CQ_SIZE;
        hc_cq_count++;

        hc_done_count++;
        if ((hc_ctrl & HC_CTRL_IRQ_EN) != 0u) {
            hc_irq |= HC_IRQ_DONE;
        }

        completed++;
    }

    /* The doorbell is serviced once the notified work has been drained;
     * otherwise it stays pending so later hc_run() calls can advance the
     * remaining descriptors. */
    if (hc_ring_count == 0u) {
        hc_doorbell_pending = 0;
    }

    return (int)completed;
}

int hc_pop(uint32_t *addr, uint32_t *status)
{
    if (addr == NULL || status == NULL) {
        return -HC_EINVAL;
    }
    if (hc_cq_count == 0u) {
        return 0;
    }

    *addr = hc_cq[hc_cq_head].addr;
    *status = hc_cq[hc_cq_head].status;
    hc_cq_head = (hc_cq_head + 1u) % (unsigned)HC_CQ_SIZE;
    hc_cq_count--;

    return 1;
}
