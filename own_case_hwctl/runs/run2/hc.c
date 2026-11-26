#include "hc.h"

/*
 * Minimal DMA controller model.
 *
 * State is kept entirely in this module's static tables: a 4-entry descriptor
 * ring (FIFO), a 4-entry completion queue (FIFO) and the MMIO register file.
 * No dynamic allocation, no threads, no signals/atomics, no host I/O.
 */

struct hc_desc {
    uint32_t addr;
    uint32_t len;
};

struct hc_state {
    int enabled;
    int irq_en;
    int doorbell;                /* pending doorbell notification */
    uint32_t irq;                /* latched completion interrupt bits */
    uint32_t done_count;         /* completions produced since reset */

    struct hc_desc ring[HC_RING_SIZE];
    unsigned ring_head;
    unsigned ring_tail;
    unsigned ring_count;

    uint32_t cq_addr[HC_CQ_SIZE];
    uint32_t cq_status[HC_CQ_SIZE];
    unsigned cq_head;
    unsigned cq_tail;
    unsigned cq_count;
};

static struct hc_state hc;

int hc_init(void)
{
    static const struct hc_state empty;
    hc = empty;
    return 0;
}

int hc_mmio_write(uint32_t off, uint32_t val)
{
    switch (off) {
    case HC_CTRL:
        /* RESET is self-clearing and takes precedence over ENABLE/IRQ_EN. */
        if ((val & HC_CTRL_RESET) != 0u) {
            return hc_init();
        }
        hc.enabled = (val & HC_CTRL_ENABLE) != 0u;
        hc.irq_en  = (val & HC_CTRL_IRQ_EN) != 0u;
        return 0;

    case HC_DOORBELL:
        /* Any value notifies the device; reads always return 0. */
        hc.doorbell = 1;
        return 0;

    case HC_IRQ:
        /* Write 1 to clear the completion interrupt. */
        if ((val & HC_IRQ_DONE) != 0u) {
            hc.irq &= ~(uint32_t)HC_IRQ_DONE;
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
    case HC_CTRL: {
        uint32_t v = 0u;
        if (hc.enabled) {
            v |= HC_CTRL_ENABLE;
        }
        if (hc.irq_en) {
            v |= HC_CTRL_IRQ_EN;
        }
        return v;
    }

    case HC_STATUS: {
        uint32_t v = 0u;
        if (hc.ring_count != 0u) {
            v |= HC_STATUS_BUSY;
        }
        v |= (hc.done_count & 0xFFu) << HC_STATUS_DONE_SHIFT;
        return v;
    }

    case HC_IRQ:
        return hc.irq;

    case HC_DOORBELL:
    case HC_ERROR:
    default:
        return 0u;
    }
}

int hc_submit(uint32_t addr, uint32_t len)
{
    if (!hc.enabled) {
        return -HC_EINVAL;
    }
    if (len == 0u || addr >= HC_WINDOW) {
        return -HC_EINVAL;
    }
    if (len > HC_WINDOW - addr) {
        return -HC_EINVAL;
    }
    if (hc.ring_count >= HC_RING_SIZE) {
        return -HC_EBUSY;
    }

    hc.ring[hc.ring_tail].addr = addr;
    hc.ring[hc.ring_tail].len = len;
    hc.ring_tail = (hc.ring_tail + 1u) % HC_RING_SIZE;
    hc.ring_count++;
    return 0;
}

int hc_run(unsigned max)
{
    unsigned done = 0u;

    if (!hc.enabled) {
        return -HC_EINVAL;
    }
    if (!hc.doorbell) {
        return 0;
    }
    hc.doorbell = 0;

    while (done < max && hc.ring_count != 0u && hc.cq_count < HC_CQ_SIZE) {
        struct hc_desc d = hc.ring[hc.ring_head];

        hc.ring_head = (hc.ring_head + 1u) % HC_RING_SIZE;
        hc.ring_count--;

        hc.cq_addr[hc.cq_tail] = d.addr;
        hc.cq_status[hc.cq_tail] = 0u;
        hc.cq_tail = (hc.cq_tail + 1u) % HC_CQ_SIZE;
        hc.cq_count++;

        hc.done_count++;
        if (hc.irq_en) {
            hc.irq |= HC_IRQ_DONE;
        }
        done++;
    }

    return (int)done;
}

int hc_pop(uint32_t *addr, uint32_t *status)
{
    if (addr == NULL || status == NULL) {
        return -HC_EINVAL;
    }
    if (hc.cq_count == 0u) {
        return 0;
    }

    *addr = hc.cq_addr[hc.cq_head];
    *status = hc.cq_status[hc.cq_head];
    hc.cq_head = (hc.cq_head + 1u) % HC_CQ_SIZE;
    hc.cq_count--;
    return 1;
}
