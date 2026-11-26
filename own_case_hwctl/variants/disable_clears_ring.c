#include "hc.h"

#include <string.h>

static int enabled;
static int irq_en;
static int pending;
static int irq;
static uint32_t done_count;

static uint32_t ring[HC_RING_SIZE];
static unsigned rhead, rtail, rcount;

typedef struct { uint32_t addr, status; } completion;
static completion cq[HC_CQ_SIZE];
static unsigned chead, ctail, ccount;

static void clear_all(void) {
    enabled = irq_en = pending = irq = 0;
    done_count = 0;
    rhead = rtail = rcount = 0;
    chead = ctail = ccount = 0;
    memset(ring, 0, sizeof ring);
    memset(cq, 0, sizeof cq);
}

int hc_init(void) {
    clear_all();
    return 0;
}

int hc_mmio_write(uint32_t off, uint32_t val) {
    switch (off) {
    case HC_CTRL:
        if (val & HC_CTRL_RESET) {
            clear_all();
            return 0;
        }
        enabled = (val & HC_CTRL_ENABLE) ? 1 : 0;
        if (!enabled) rcount = 0;
        irq_en = (val & HC_CTRL_IRQ_EN) ? 1 : 0;
        return 0;
    case HC_DOORBELL:
        if (enabled) pending = 1;
        return 0;
    case HC_IRQ:
        if (val & HC_IRQ_DONE) irq = 0;
        return 0;
    case HC_STATUS:
    case HC_ERROR:
        return 0;
    default:
        return 0;
    }
}

uint32_t hc_mmio_read(uint32_t off) {
    switch (off) {
    case HC_CTRL:
        return (uint32_t)((enabled ? HC_CTRL_ENABLE : 0u) | (irq_en ? HC_CTRL_IRQ_EN : 0u));
    case HC_STATUS:
        return (rcount ? HC_STATUS_BUSY : 0u) | ((done_count & 0xFFu) << HC_STATUS_DONE_SHIFT);
    case HC_DOORBELL:
        return 0;
    case HC_IRQ:
        return (uint32_t)(irq ? HC_IRQ_DONE : 0u);
    case HC_ERROR:
        return 0;
    default:
        return 0;
    }
}

int hc_submit(uint32_t addr, uint32_t len) {
    if (!enabled) return -HC_EINVAL;
    if (len == 0) return -HC_EINVAL;
    if ((uint64_t)addr + len > (uint64_t)HC_WINDOW) return -HC_EINVAL;
    if (rcount >= HC_RING_SIZE) return -HC_EBUSY;
    ring[rtail] = addr;
    rtail = (rtail + 1) % HC_RING_SIZE;
    rcount++;
    return 0;
}

int hc_run(unsigned max) {
    unsigned n = 0;
    if (max == 0 || !enabled || !pending) return 0;
    while (n < max && rcount > 0 && ccount < HC_CQ_SIZE) {
        uint32_t addr = ring[rhead];
        rhead = (rhead + 1) % HC_RING_SIZE;
        rcount--;
        cq[ctail].addr = addr;
        cq[ctail].status = 0;
        ctail = (ctail + 1) % HC_CQ_SIZE;
        ccount++;
        done_count = (done_count + 1) & 0xFFu;
        if (irq_en) irq = 1;
        n++;
    }
    if (rcount == 0) pending = 0;
    return (int)n;
}

int hc_pop(uint32_t *addr, uint32_t *status) {
    if (addr == NULL || status == NULL) return -HC_EINVAL;
    if (ccount == 0) return 0;
    *addr = cq[chead].addr;
    *status = cq[chead].status;
    chead = (chead + 1) % HC_CQ_SIZE;
    ccount--;
    return 1;
}
