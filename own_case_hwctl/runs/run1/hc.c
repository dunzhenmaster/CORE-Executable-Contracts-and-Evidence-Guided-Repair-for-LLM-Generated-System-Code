#include "hc.h"

#include <stdint.h>

/* One ring entry: a submitted buffer range. The device never touches the
 * buffer bytes; the length is kept for completeness of the model. */
typedef struct {
    uint32_t addr;
    uint32_t len;
} hc_desc;

/* One completion entry. */
typedef struct {
    uint32_t addr;
    uint32_t status;
} hc_comp;

static struct {
    int enabled;
    int irq_en;

    hc_desc ring[HC_RING_SIZE];
    unsigned ring_head;
    unsigned ring_tail;
    unsigned ring_count;

    hc_comp cq[HC_CQ_SIZE];
    unsigned cq_head;
    unsigned cq_tail;
    unsigned cq_count;

    int doorbell_pending;
    uint32_t irq;
    uint32_t done;
} hc;

static void hc_reset_state(void) {
    hc.enabled = 0;
    hc.irq_en = 0;

    hc.ring_head = 0u;
    hc.ring_tail = 0u;
    hc.ring_count = 0u;

    hc.cq_head = 0u;
    hc.cq_tail = 0u;
    hc.cq_count = 0u;

    hc.doorbell_pending = 0;
    hc.irq = 0u;
    hc.done = 0u;
}

int hc_init(void) {
    hc_reset_state();
    return 0;
}

int hc_mmio_write(uint32_t off, uint32_t val) {
    switch (off) {
    case HC_CTRL:
        /* RESET is self-clearing and takes precedence over the other bits in
         * the same write. */
        if (val & HC_CTRL_RESET) {
            hc_reset_state();
            return 0;
        }
        hc.enabled = (val & HC_CTRL_ENABLE) ? 1 : 0;
        hc.irq_en = (val & HC_CTRL_IRQ_EN) ? 1 : 0;
        return 0;

    case HC_DOORBELL:
        if (!hc.enabled) return -HC_EINVAL;
        if (hc.ring_count > 0u) hc.doorbell_pending = 1;
        return 0;

    case HC_IRQ:
        /* Write 1 to clear the completion bit. */
        if (val & HC_IRQ_DONE) hc.irq &= ~(uint32_t)HC_IRQ_DONE;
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

uint32_t hc_mmio_read(uint32_t off) {
    switch (off) {
    case HC_CTRL:
        return (hc.enabled ? (uint32_t)HC_CTRL_ENABLE : 0u) |
               (hc.irq_en ? (uint32_t)HC_CTRL_IRQ_EN : 0u);

    case HC_STATUS:
        return (hc.ring_count > 0u ? (uint32_t)HC_STATUS_BUSY : 0u) |
               ((hc.done & 0xFFu) << HC_STATUS_DONE_SHIFT);

    case HC_DOORBELL:
        return 0u;

    case HC_IRQ:
        return hc.irq & (uint32_t)HC_IRQ_DONE;

    case HC_ERROR:
        return 0u;

    default:
        return 0u;
    }
}

int hc_submit(uint32_t addr, uint32_t len) {
    if (!hc.enabled) return -HC_EINVAL;
    if (len == 0u) return -HC_EINVAL;
    if ((uint64_t)addr + (uint64_t)len > (uint64_t)HC_WINDOW) {
        return -HC_EINVAL;
    }
    if (hc.ring_count >= (unsigned)HC_RING_SIZE) return -HC_EBUSY;

    hc.ring[hc.ring_tail].addr = addr;
    hc.ring[hc.ring_tail].len = len;
    hc.ring_tail = (hc.ring_tail + 1u) % (unsigned)HC_RING_SIZE;
    hc.ring_count++;
    return 0;
}

int hc_run(unsigned max) {
    unsigned n = 0u;

    if (!hc.enabled) return -HC_EINVAL;
    if (!hc.doorbell_pending) return 0;

    while (n < max && hc.ring_count > 0u && hc.cq_count < (unsigned)HC_CQ_SIZE) {
        hc_desc d = hc.ring[hc.ring_head];
        hc.ring_head = (hc.ring_head + 1u) % (unsigned)HC_RING_SIZE;
        hc.ring_count--;

        hc.cq[hc.cq_tail].addr = d.addr;
        hc.cq[hc.cq_tail].status = 0u;
        hc.cq_tail = (hc.cq_tail + 1u) % (unsigned)HC_CQ_SIZE;
        hc.cq_count++;

        hc.done++;
        if (hc.irq_en) hc.irq |= (uint32_t)HC_IRQ_DONE;
        n++;
    }

    /* The device stays armed only while it still has work queued. */
    if (hc.ring_count == 0u) hc.doorbell_pending = 0;

    return (int)n;
}

int hc_pop(uint32_t *addr, uint32_t *status) {
    if (addr == NULL || status == NULL) return -HC_EINVAL;
    if (hc.cq_count == 0u) return 0;

    *addr = hc.cq[hc.cq_head].addr;
    *status = hc.cq[hc.cq_head].status;
    hc.cq_head = (hc.cq_head + 1u) % (unsigned)HC_CQ_SIZE;
    hc.cq_count--;
    return 1;
}
