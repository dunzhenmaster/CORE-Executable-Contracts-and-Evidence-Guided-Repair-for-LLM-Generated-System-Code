#include "hc.h"

/*
 * Minimal DMA controller model.
 *
 * All state lives in fixed static tables: a 4-slot descriptor ring, a 4-slot
 * completion queue, and a few MMIO register latches. No allocation, threads,
 * signals, atomics or I/O.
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

static uint32_t g_ctrl;        /* latched CTRL bits (ENABLE / IRQ_EN) */
static uint32_t g_irq;         /* latched completion interrupt bits */
static uint32_t g_done;        /* total completions; low 8 bits reported */

static unsigned int g_ring_head;
static unsigned int g_ring_tail;
static unsigned int g_ring_count;
static unsigned int g_cq_head;
static unsigned int g_cq_tail;
static unsigned int g_cq_count;

static int g_doorbell;         /* pending doorbell notification */

static void hc_reset(void)
{
    g_ctrl = 0;
    g_irq = 0;
    g_done = 0;

    g_ring_head = 0;
    g_ring_tail = 0;
    g_ring_count = 0;

    g_cq_head = 0;
    g_cq_tail = 0;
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
        /* RESET takes priority and leaves the controller fully quiesced. */
        if (val & HC_CTRL_RESET) {
            hc_reset();
            return 0;
        }
        g_ctrl = val & (HC_CTRL_ENABLE | HC_CTRL_IRQ_EN);
        return 0;

    case HC_DOORBELL:
        /* Any value notifies the device; hc_run() consumes the notification. */
        g_doorbell = 1;
        return 0;

    case HC_IRQ:
        if (val & HC_IRQ_DONE)
            g_irq &= ~(uint32_t)HC_IRQ_DONE;
        return 0;

    case HC_STATUS:
    case HC_ERROR:
        /* Read-only registers: writes are dropped. */
        return 0;

    default:
        /* Unknown offsets: writes ignored. */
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
        /* Doorbell is write-only and always reads as 0. */
        return 0;

    case HC_IRQ:
        return g_irq & HC_IRQ_DONE;

    case HC_ERROR:
        /* Error latch stays 0 in this task. */
        return 0;

    default:
        /* Unknown offsets read as 0. */
        return 0;
    }
}

int hc_submit(uint32_t addr, uint32_t len)
{
    /* [addr, addr+len) must fit inside [0, HC_WINDOW); len >= 1. */
    if (len == 0u || len > HC_WINDOW || addr > (HC_WINDOW - len))
        return -HC_EINVAL;

    if ((g_ctrl & HC_CTRL_ENABLE) == 0u)
        return -HC_EINVAL;

    if (g_ring_count >= HC_RING_SIZE)
        return -HC_EBUSY;

    g_ring[g_ring_tail].addr = addr;
    g_ring[g_ring_tail].len = len;
    g_ring_tail = (g_ring_tail + 1u) % HC_RING_SIZE;
    g_ring_count++;

    return 0;
}

int hc_run(unsigned max)
{
    unsigned int completed = 0;

    if ((g_ctrl & HC_CTRL_ENABLE) == 0u)
        return 0;

    /*
     * The device only moves descriptors after a doorbell. Each descriptor
     * becomes one (addr, status=0) completion in FIFO order, and processing
     * stops at the caller's budget, an empty ring, or a full completion queue.
     */
    while (completed < max &&
           g_doorbell != 0 &&
           g_ring_count > 0u &&
           g_cq_count < HC_CQ_SIZE) {
        uint32_t addr = g_ring[g_ring_head].addr;

        g_ring_head = (g_ring_head + 1u) % HC_RING_SIZE;
        g_ring_count--;

        g_cq[g_cq_tail].addr = addr;
        g_cq[g_cq_tail].status = 0;
        g_cq_tail = (g_cq_tail + 1u) % HC_CQ_SIZE;
        g_cq_count++;

        g_done++;
        completed++;
    }

    /* Once the ring drains, the notification is consumed. */
    if (g_ring_count == 0u)
        g_doorbell = 0;

    if (completed > 0u && (g_ctrl & HC_CTRL_IRQ_EN) != 0u)
        g_irq |= HC_IRQ_DONE;

    return (int)completed;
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
