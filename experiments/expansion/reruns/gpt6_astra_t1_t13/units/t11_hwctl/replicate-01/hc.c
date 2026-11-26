#include "hc.h"

struct hc_descriptor {
    uint32_t addr;
    uint32_t len;
};

struct hc_completion {
    uint32_t addr;
    uint32_t status;
};

static struct {
    uint32_t ctrl;
    uint32_t irq;
    unsigned doorbell;
    struct hc_descriptor ring[HC_RING_SIZE];
    unsigned ring_head;
    unsigned ring_tail;
    unsigned ring_count;
    struct hc_completion cq[HC_CQ_SIZE];
    unsigned cq_head;
    unsigned cq_tail;
    unsigned cq_count;
} hc;

int hc_init(void)
{
    unsigned i;

    hc.ctrl = 0;
    hc.irq = 0;
    hc.doorbell = 0;
    hc.ring_head = 0;
    hc.ring_tail = 0;
    hc.ring_count = 0;
    hc.cq_head = 0;
    hc.cq_tail = 0;
    hc.cq_count = 0;
    for (i = 0; i < HC_RING_SIZE; ++i) {
        hc.ring[i].addr = 0;
        hc.ring[i].len = 0;
    }
    for (i = 0; i < HC_CQ_SIZE; ++i) {
        hc.cq[i].addr = 0;
        hc.cq[i].status = 0;
    }
    return 0;
}

int hc_mmio_write(uint32_t off, uint32_t val)
{
    switch (off) {
    case HC_CTRL:
        if (val & HC_CTRL_RESET)
            return hc_init();
        hc.ctrl = val & (HC_CTRL_ENABLE | HC_CTRL_IRQ_EN);
        return 0;
    case HC_STATUS:
    case HC_ERROR:
        return -HC_EINVAL;
    case HC_DOORBELL:
        if (!(hc.ctrl & HC_CTRL_ENABLE))
            return -HC_EINVAL;
        hc.doorbell = 1;
        return 0;
    case HC_IRQ:
        hc.irq &= ~(val & HC_IRQ_DONE);
        return 0;
    default:
        return 0;
    }
}

uint32_t hc_mmio_read(uint32_t off)
{
    switch (off) {
    case HC_CTRL:
        return hc.ctrl;
    case HC_STATUS:
        return (hc.ring_count ? HC_STATUS_BUSY : 0u) |
               ((uint32_t)hc.cq_count << HC_STATUS_DONE_SHIFT);
    case HC_IRQ:
        return hc.irq;
    case HC_DOORBELL:
    case HC_ERROR:
    default:
        return 0;
    }
}

int hc_submit(uint32_t addr, uint32_t len)
{
    if (!(hc.ctrl & HC_CTRL_ENABLE))
        return -HC_EINVAL;
    /* Subtract only after validating addr, so range validation cannot wrap. */
    if (len == 0 || addr >= HC_WINDOW || len > HC_WINDOW - addr)
        return -HC_EINVAL;
    if (hc.ring_count == HC_RING_SIZE)
        return -HC_EBUSY;

    hc.ring[hc.ring_tail].addr = addr;
    hc.ring[hc.ring_tail].len = len;
    hc.ring_tail = (hc.ring_tail + 1u) % HC_RING_SIZE;
    ++hc.ring_count;
    return 0;
}

int hc_run(unsigned max)
{
    unsigned completed = 0;

    if (!(hc.ctrl & HC_CTRL_ENABLE))
        return -HC_EINVAL;
    if (!hc.doorbell)
        return 0;

    /* A full CQ leaves the descriptor and its notification pending. */
    while (completed < max && hc.ring_count != 0 &&
           hc.cq_count < HC_CQ_SIZE) {
        hc.cq[hc.cq_tail].addr = hc.ring[hc.ring_head].addr;
        hc.cq[hc.cq_tail].status = 0;
        hc.cq_tail = (hc.cq_tail + 1u) % HC_CQ_SIZE;
        ++hc.cq_count;
        hc.ring_head = (hc.ring_head + 1u) % HC_RING_SIZE;
        --hc.ring_count;
        ++completed;
        if (hc.ctrl & HC_CTRL_IRQ_EN)
            hc.irq |= HC_IRQ_DONE;
    }
    if (hc.ring_count == 0)
        hc.doorbell = 0;
    return (int)completed;
}

int hc_pop(uint32_t *addr, uint32_t *status)
{
    if (addr == NULL || status == NULL)
        return -HC_EINVAL;
    if (hc.cq_count == 0)
        return 0;

    *addr = hc.cq[hc.cq_head].addr;
    *status = hc.cq[hc.cq_head].status;
    hc.cq_head = (hc.cq_head + 1u) % HC_CQ_SIZE;
    --hc.cq_count;
    return 1;
}
