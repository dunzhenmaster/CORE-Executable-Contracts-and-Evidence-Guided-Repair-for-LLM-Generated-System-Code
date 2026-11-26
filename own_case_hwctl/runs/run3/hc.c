#include "hc.h"

/*
 * Minimal DMA controller model.
 *
 * All state lives in fixed static tables: a 4-entry descriptor ring, a
 * 4-entry completion queue, and the MMIO register state.  The device never
 * touches buffer contents; submitting only enqueues a descriptor and
 * completing only records (addr, status = 0).
 */

/* Register state.  Only the writable control bits are kept. */
static uint32_t g_ctrl;   /* HC_CTRL_ENABLE | HC_CTRL_IRQ_EN */
static uint32_t g_irq;    /* HC_IRQ_DONE */
static uint32_t g_done;   /* completions produced since reset */
static int g_doorbell;    /* pending doorbell notification */

/* Descriptor ring (stores the buffer address of each descriptor). */
static uint32_t g_ring[HC_RING_SIZE];
static unsigned g_ring_head;
static unsigned g_ring_tail;
static unsigned g_ring_count;

/* Completion queue (entries are (addr, status), status is always 0). */
static uint32_t g_cq_addr[HC_CQ_SIZE];
static unsigned g_cq_head;
static unsigned g_cq_tail;
static unsigned g_cq_count;

static void hc_reset_state(void)
{
    g_ctrl = 0;
    g_irq = 0;
    g_done = 0;
    g_doorbell = 0;

    g_ring_head = 0;
    g_ring_tail = 0;
    g_ring_count = 0;

    g_cq_head = 0;
    g_cq_tail = 0;
    g_cq_count = 0;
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
        if (val & HC_CTRL_RESET) {
            /* RESET is a write-1-to-reset bit: it resets the whole
             * controller and self-clears (CTRL reads back 0). */
            hc_reset_state();
        } else {
            g_ctrl = val & (HC_CTRL_ENABLE | HC_CTRL_IRQ_EN);
        }
        return 0;

    case HC_DOORBELL:
        if (!(g_ctrl & HC_CTRL_ENABLE)) {
            return -HC_EINVAL;
        }
        /* Any value notifies. */
        g_doorbell = 1;
        return 0;

    case HC_IRQ:
        if (val & HC_IRQ_DONE) {
            g_irq &= ~(uint32_t)HC_IRQ_DONE;
        }
        return 0;

    case HC_STATUS:
    case HC_ERROR:
        /* Read-only registers reject writes. */
        return -HC_EINVAL;

    default:
        /* Unknown offsets ignore writes. */
        return 0;
    }
}

uint32_t hc_mmio_read(uint32_t off)
{
    switch (off) {
    case HC_CTRL:
        return g_ctrl & (HC_CTRL_ENABLE | HC_CTRL_IRQ_EN);

    case HC_STATUS:
        return (g_ring_count > 0 ? HC_STATUS_BUSY : 0u) |
               ((g_done & 0xFFu) << HC_STATUS_DONE_SHIFT);

    case HC_DOORBELL:
        return 0;

    case HC_IRQ:
        return g_irq & HC_IRQ_DONE;

    case HC_ERROR:
        return 0;

    default:
        return 0;
    }
}

int hc_submit(uint32_t addr, uint32_t len)
{
    if (!(g_ctrl & HC_CTRL_ENABLE)) {
        return -HC_EINVAL;
    }
    if (len == 0 || addr >= HC_WINDOW || len > HC_WINDOW - addr) {
        return -HC_EINVAL;
    }
    if (g_ring_count >= HC_RING_SIZE) {
        return -HC_EBUSY;
    }

    g_ring[g_ring_tail] = addr;
    g_ring_tail = (g_ring_tail + 1u) % HC_RING_SIZE;
    g_ring_count++;
    return 0;
}

int hc_run(unsigned max)
{
    unsigned n = 0;

    if (!(g_ctrl & HC_CTRL_ENABLE)) {
        return -HC_EINVAL;
    }
    if (!g_doorbell) {
        return 0;
    }
    if (g_ring_count == 0) {
        /* Doorbell with no outstanding work: nothing to do. */
        g_doorbell = 0;
        return 0;
    }

    while (n < max && g_ring_count > 0 && g_cq_count < HC_CQ_SIZE) {
        uint32_t addr = g_ring[g_ring_head];

        g_ring_head = (g_ring_head + 1u) % HC_RING_SIZE;
        g_ring_count--;

        g_cq_addr[g_cq_tail] = addr;
        g_cq_tail = (g_cq_tail + 1u) % HC_CQ_SIZE;
        g_cq_count++;

        g_done++;
        if (g_ctrl & HC_CTRL_IRQ_EN) {
            g_irq |= HC_IRQ_DONE;
        }
        n++;
    }

    /* The doorbell stays pending until all ring work is drained (a limited
     * hc_run() or a full CQ can pause the device mid-batch). */
    if (g_ring_count == 0) {
        g_doorbell = 0;
    }
    return (int)n;
}

int hc_pop(uint32_t *addr, uint32_t *status)
{
    if (addr == NULL || status == NULL) {
        return -HC_EINVAL;
    }
    if (g_cq_count == 0) {
        return 0;
    }

    *addr = g_cq_addr[g_cq_head];
    *status = 0;
    g_cq_head = (g_cq_head + 1u) % HC_CQ_SIZE;
    g_cq_count--;
    return 1;
}
