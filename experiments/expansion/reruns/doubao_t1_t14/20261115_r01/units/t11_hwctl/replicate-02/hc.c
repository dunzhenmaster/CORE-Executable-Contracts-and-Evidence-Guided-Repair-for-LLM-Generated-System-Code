#include "hc.h"

/*
 * Minimal DMA controller model.
 *
 * All state is fixed-size static storage: a 4-entry descriptor ring, a
 * 4-entry completion queue (both circular), plus the MMIO register state.
 * No allocation, threads, signals, atomics, or I/O.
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
static unsigned       g_ring_head;   /* device consumes here */
static unsigned       g_ring_tail;   /* driver enqueues here */
static unsigned       g_ring_count;

static struct hc_comp g_cq[HC_CQ_SIZE];
static unsigned       g_cq_head;     /* driver pops here */
static unsigned       g_cq_tail;     /* device pushes here */
static unsigned       g_cq_count;

static uint32_t g_ctrl;             /* CTRL latch */
static uint32_t g_irq;              /* IRQ latch */
static uint32_t g_done;             /* total completed descriptors */
static int      g_doorbell;         /* pending doorbell */

static void hc_reset_state(void)
{
    g_ring_head = 0;
    g_ring_tail = 0;
    g_ring_count = 0;
    g_cq_head = 0;
    g_cq_tail = 0;
    g_cq_count = 0;
    g_ctrl = 0;
    g_irq = 0;
    g_done = 0;
    g_doorbell = 0;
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
            hc_reset_state();
            return 0;
        }
        g_ctrl = val;
        return 0;

    case HC_DOORBELL:
        /* Any write notifies the device; value is irrelevant. */
        g_doorbell = 1;
        return 0;

    case HC_IRQ:
        /* Write-1-to-clear on bit 0; other bits are ignored. */
        if (val & HC_IRQ_DONE)
            g_irq &= ~(uint32_t)HC_IRQ_DONE;
        return 0;

    case HC_STATUS:
    case HC_ERROR:
        /* Read-only registers: writes are ignored. */
        return 0;

    default:
        /* Unknown offsets: writes are ignored. */
        return 0;
    }
}

uint32_t hc_mmio_read(uint32_t off)
{
    switch (off) {
    case HC_CTRL:
        return g_ctrl;

    case HC_STATUS: {
        uint32_t v = 0;
        if (g_ring_count != 0)
            v |= HC_STATUS_BUSY;
        v |= (g_done & 0xFFu) << HC_STATUS_DONE_SHIFT;
        return v;
    }

    case HC_DOORBELL:
        /* Doorbell is write-only and always reads as 0. */
        return 0;

    case HC_IRQ:
        return g_irq;

    case HC_ERROR:
        return 0;

    default:
        return 0;
    }
}

int hc_submit(uint32_t addr, uint32_t len)
{
    /* Controller must be enabled. */
    if (!(g_ctrl & HC_CTRL_ENABLE))
        return -HC_EINVAL;

    /* Range must be non-empty and fit inside the MMIO window. */
    if (len == 0u || addr >= HC_WINDOW || len > HC_WINDOW - addr)
        return -HC_EINVAL;

    if (g_ring_count == HC_RING_SIZE)
        return -HC_EBUSY;

    g_ring[g_ring_tail].addr = addr;
    g_ring[g_ring_tail].len = len;
    g_ring_tail = (g_ring_tail + 1u) % HC_RING_SIZE;
    g_ring_count++;
    return 0;
}

int hc_run(unsigned max)
{
    unsigned completed = 0;

    /* The device only advances after a doorbell notification. */
    if (!g_doorbell)
        return 0;

    while (completed < max &&
           g_ring_count > 0u &&
           g_cq_count < HC_CQ_SIZE) {
        struct hc_desc d = g_ring[g_ring_head];

        g_ring_head = (g_ring_head + 1u) % HC_RING_SIZE;
        g_ring_count--;

        /* Completion: buffer contents are never touched; status is 0. */
        g_cq[g_cq_tail].addr = d.addr;
        g_cq[g_cq_tail].status = 0;
        g_cq_tail = (g_cq_tail + 1u) % HC_CQ_SIZE;
        g_cq_count++;

        g_done++;
        completed++;

        if (g_ctrl & HC_CTRL_IRQ_EN)
            g_irq |= HC_IRQ_DONE;
    }

    /* The notification stays pending until the ring is fully drained. */
    if (g_ring_count == 0u)
        g_doorbell = 0;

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
