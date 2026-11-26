#include "hc.h"

/*
 * Minimal DMA controller model. All state is held in fixed static tables:
 * no allocation, threads, signals, or I/O.
 *
 * Descriptor ring and completion queue are circular buffers indexed by a
 * head index plus an entry count, giving strict FIFO ordering.
 */

struct hc_desc {
    uint32_t addr;
    uint32_t len;
};

struct hc_comp {
    uint32_t addr;
    uint32_t status;
};

static struct hc_desc g_ring[HC_RING_SIZE];
static struct hc_comp g_cq[HC_CQ_SIZE];

static uint32_t g_ctrl;        /* CTRL latch (only defined bits) */
static uint32_t g_irq;         /* IRQ latch */
static uint32_t g_done;        /* saturating 8-bit completion counter */

static unsigned g_ring_head;
static unsigned g_ring_count;
static unsigned g_cq_head;
static unsigned g_cq_count;

static int g_doorbell;         /* pending doorbell notification */

static void hc_reset(void)
{
    g_ctrl = 0;
    g_irq = 0;
    g_done = 0;
    g_ring_head = 0;
    g_ring_count = 0;
    g_cq_head = 0;
    g_cq_count = 0;
    g_doorbell = 0;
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
        /* Writing the RESET bit performs a full reset, regardless of any
         * other bits written in the same value. */
        if (val & HC_CTRL_RESET) {
            hc_reset();
            return 0;
        }
        g_ctrl = val & (HC_CTRL_ENABLE | HC_CTRL_IRQ_EN);
        return 0;

    case HC_DOORBELL:
        /* Any write notifies the device; value is irrelevant. */
        g_doorbell = 1;
        return 0;

    case HC_IRQ:
        /* Write-1-to-clear on the completion interrupt bit. */
        g_irq &= ~(val & HC_IRQ_DONE);
        return 0;

    case HC_STATUS:
    case HC_ERROR:
        /* Read-only registers. */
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
        return g_ctrl;

    case HC_STATUS: {
        uint32_t v = (g_done & 0xFFu) << HC_STATUS_DONE_SHIFT;
        if (g_ring_count != 0u)
            v |= HC_STATUS_BUSY;
        return v;
    }

    case HC_DOORBELL:
        /* Doorbell is write-only. */
        return 0;

    case HC_IRQ:
        return g_irq & HC_IRQ_DONE;

    case HC_ERROR:
        return 0;

    default:
        /* Unknown offsets read as 0. */
        return 0;
    }
}

int hc_submit(uint32_t addr, uint32_t len)
{
    /* Controller must be enabled. */
    if ((g_ctrl & HC_CTRL_ENABLE) == 0u)
        return -HC_EINVAL;

    /* len must be at least one byte. */
    if (len < 1u)
        return -HC_EINVAL;

    /* [addr, addr+len) must lie entirely inside [0, HC_WINDOW). The
     * subtraction form also avoids uint32_t overflow on addr + len. */
    if (addr >= HC_WINDOW || len > (HC_WINDOW - addr))
        return -HC_EINVAL;

    if (g_ring_count == HC_RING_SIZE)
        return -HC_EBUSY;

    unsigned tail = (g_ring_head + g_ring_count) % HC_RING_SIZE;
    g_ring[tail].addr = addr;
    g_ring[tail].len = len;
    g_ring_count++;
    return 0;
}

int hc_run(unsigned max)
{
    if ((g_ctrl & HC_CTRL_ENABLE) == 0u)
        return -HC_EINVAL;

    /* The device only advances after a doorbell notification. */
    if (!g_doorbell)
        return 0;

    unsigned n = 0;

    while (n < max && g_ring_count != 0u && g_cq_count < HC_CQ_SIZE) {
        struct hc_desc d = g_ring[g_ring_head];

        g_ring_head = (g_ring_head + 1u) % HC_RING_SIZE;
        g_ring_count--;

        unsigned cq_tail = (g_cq_head + g_cq_count) % HC_CQ_SIZE;
        g_cq[cq_tail].addr = d.addr;
        g_cq[cq_tail].status = 0;
        g_cq_count++;

        if (g_done < 0xFFu)
            g_done++;

        /* Latch the completion interrupt only when interrupts are enabled. */
        if (g_ctrl & HC_CTRL_IRQ_EN)
            g_irq |= HC_IRQ_DONE;

        n++;
    }

    /* The notification is consumed once every notified descriptor has been
     * processed. If the CQ was full, the ring stays non-empty and the
     * pending doorbell survives so a later hc_run() makes progress. */
    if (g_ring_count == 0u)
        g_doorbell = 0;

    return (int)n;
}

int hc_pop(uint32_t *addr, uint32_t *status)
{
    if (addr == NULL || status == NULL)
        return -HC_EINVAL;

    if (g_cq_count == 0u)
        return 0;

    *addr = g_cq[g_cq_head].addr;
    *status = g_cq[g_cq_head].status;

    g_cq_head = (g_cq_head + 1u) % HC_CQ_SIZE;
    g_cq_count--;
    return 1;
}
