#include "hc.h"

struct hc_desc {
    uint32_t addr;
    uint32_t len;
};

struct hc_comp {
    uint32_t addr;
    uint32_t status;
};

static struct {
    uint32_t ctrl;
    uint32_t irq;
    uint32_t done;
    struct hc_desc ring[HC_RING_SIZE];
    unsigned rhead;
    unsigned rtail;
    unsigned rcount;
    struct hc_comp cq[HC_CQ_SIZE];
    unsigned chead;
    unsigned ctail;
    unsigned ccount;
    unsigned doorbell;
} hc;

int hc_init(void)
{
    hc.ctrl = 0;
    hc.irq = 0;
    hc.done = 0;
    hc.rhead = 0;
    hc.rtail = 0;
    hc.rcount = 0;
    hc.chead = 0;
    hc.ctail = 0;
    hc.ccount = 0;
    hc.doorbell = 0;
    return 0;
}

int hc_mmio_write(uint32_t off, uint32_t val)
{
    switch (off) {
    case HC_CTRL:
        if (val & HC_CTRL_RESET) {
            (void)hc_init();
            return 0;
        }
        hc.ctrl = val & (HC_CTRL_ENABLE | HC_CTRL_IRQ_EN);
        return 0;
    case HC_DOORBELL:
        hc.doorbell = 1;
        return 0;
    case HC_IRQ:
        if (val & HC_IRQ_DONE)
            hc.irq = 0;
        return 0;
    case HC_STATUS:
    case HC_ERROR:
        return -HC_EINVAL;
    default:
        return 0;
    }
}

uint32_t hc_mmio_read(uint32_t off)
{
    switch (off) {
    case HC_CTRL:
        return hc.ctrl;
    case HC_STATUS: {
        uint32_t v = 0;
        if (hc.rcount != 0)
            v |= HC_STATUS_BUSY;
        v |= (hc.done & 0xffu) << HC_STATUS_DONE_SHIFT;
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
    if ((hc.ctrl & HC_CTRL_ENABLE) == 0)
        return -HC_EINVAL;
    if (len == 0 || addr >= HC_WINDOW || len > HC_WINDOW - addr)
        return -HC_EINVAL;
    if (hc.rcount >= HC_RING_SIZE)
        return -HC_EBUSY;

    hc.ring[hc.rtail].addr = addr;
    hc.ring[hc.rtail].len = len;
    hc.rtail = (hc.rtail + 1u) % HC_RING_SIZE;
    hc.rcount++;
    return 0;
}

int hc_run(unsigned max)
{
    unsigned n = 0;

    if ((hc.ctrl & HC_CTRL_ENABLE) == 0)
        return 0;
    if (hc.doorbell == 0)
        return 0;

    while (n < max && hc.rcount > 0 && hc.ccount < HC_CQ_SIZE) {
        struct hc_desc d = hc.ring[hc.rhead];

        hc.rhead = (hc.rhead + 1u) % HC_RING_SIZE;
        hc.rcount--;

        hc.cq[hc.ctail].addr = d.addr;
        hc.cq[hc.ctail].status = 0;
        hc.ctail = (hc.ctail + 1u) % HC_CQ_SIZE;
        hc.ccount++;

        hc.done++;
        if (hc.ctrl & HC_CTRL_IRQ_EN)
            hc.irq |= HC_IRQ_DONE;
        n++;
    }

    if (hc.rcount == 0)
        hc.doorbell = 0;

    return (int)n;
}

int hc_pop(uint32_t *addr, uint32_t *status)
{
    if (addr == 0 || status == 0)
        return -HC_EINVAL;
    if (hc.ccount == 0)
        return 0;

    *addr = hc.cq[hc.chead].addr;
    *status = hc.cq[hc.chead].status;
    hc.chead = (hc.chead + 1u) % HC_CQ_SIZE;
    hc.ccount--;
    return 1;
}
