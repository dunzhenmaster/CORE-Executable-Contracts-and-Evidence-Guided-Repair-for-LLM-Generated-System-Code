#include <stdint.h>
#include <stdio.h>

#include "../task/hc.h"

static int failures, checks;
static void check(const char *n, int c) { checks++; printf("%s %s\n", c ? "PASS" : "FAIL", n); if (!c) failures++; }

int main(void) {
    uint32_t a = 0xDEAD, s = 0xDEAD;
    check("init", hc_init() == 0);
    check("ctrl_init", hc_mmio_read(HC_CTRL) == 0);
    check("status_init", hc_mmio_read(HC_STATUS) == 0);
    check("submit_disabled", hc_submit(0x100, 8) == -HC_EINVAL);
    check("enable", hc_mmio_write(HC_CTRL, HC_CTRL_ENABLE) == 0);
    check("ctrl_read", hc_mmio_read(HC_CTRL) == HC_CTRL_ENABLE);
    check("submit_ok", hc_submit(0x100, 16) == 0);
    check("run_no_doorbell", hc_run(4) == 0);
    check("pop_no_doorbell", hc_pop(&a, &s) == 0);
    check("doorbell", hc_mmio_write(HC_DOORBELL, 0x55) == 0);
    check("run_one", hc_run(4) == 1);
    check("pop_one", hc_pop(&a, &s) == 1 && a == 0x100 && s == 0);
    check("pop_empty", hc_pop(&a, &s) == 0);
    check("done_count", ((hc_mmio_read(HC_STATUS) >> 16) & 0xFF) == 1);
    check("busy_clear", (hc_mmio_read(HC_STATUS) & HC_STATUS_BUSY) == 0);

    check("enable_irq", hc_mmio_write(HC_CTRL, HC_CTRL_ENABLE | HC_CTRL_IRQ_EN) == 0);
    check("submit_irq", hc_submit(0x200, 8) == 0);
    check("doorbell_irq", hc_mmio_write(HC_DOORBELL, 1) == 0);
    check("run_irq", hc_run(1) == 1);
    check("irq_set", hc_mmio_read(HC_IRQ) == HC_IRQ_DONE);
    check("irq_w1c_other", hc_mmio_write(HC_IRQ, 0x2) == 0 && hc_mmio_read(HC_IRQ) == HC_IRQ_DONE);
    check("irq_w1c", hc_mmio_write(HC_IRQ, HC_IRQ_DONE) == 0 && hc_mmio_read(HC_IRQ) == 0);
    check("pop_irq", hc_pop(&a, &s) == 1 && a == 0x200);

    {
        uint32_t st = hc_mmio_read(HC_STATUS);
        check("status_readonly", hc_mmio_write(HC_STATUS, 0xFFFFFFFFu) == 0 &&
                                hc_mmio_read(HC_STATUS) == st);
    }
    check("doorbell_read0", hc_mmio_read(HC_DOORBELL) == 0);
    check("unknown_read0", hc_mmio_read(0x40) == 0);
    check("unknown_write", hc_mmio_write(0x40, 1) == 0);

    check("reset", hc_mmio_write(HC_CTRL, HC_CTRL_RESET) == 0);
    check("reset_ctrl", hc_mmio_read(HC_CTRL) == 0);
    check("reset_status", hc_mmio_read(HC_STATUS) == 0);
    check("reset_pop", hc_pop(&a, &s) == 0);
    check("reset_submit", hc_submit(0x100, 8) == -HC_EINVAL);
    check("enable2", hc_mmio_write(HC_CTRL, HC_CTRL_ENABLE) == 0);
    check("run_no_pending", hc_run(4) == 0);
    check("doorbell_empty", hc_mmio_write(HC_DOORBELL, 1) == 0);
    check("run_empty", hc_run(4) == 0);

    check("fill", hc_submit(0x100, 8) == 0 && hc_submit(0x110, 8) == 0 && hc_submit(0x120, 8) == 0 && hc_submit(0x130, 8) == 0);
    check("ring_full", hc_submit(0x140, 8) == -HC_EBUSY);
    check("doorbell2", hc_mmio_write(HC_DOORBELL, 1) == 0);
    check("run_cq_full", hc_run(8) == 4);
    check("run_cq_blocked", hc_run(8) == 0);
    check("pop_cq", hc_pop(&a, &s) == 1 && a == 0x100);
    check("run_after_pop", hc_run(8) == 0);
    check("pop_rest", hc_pop(&a, &s) == 1 && a == 0x110 && hc_pop(&a, &s) == 1 && a == 0x120 && hc_pop(&a, &s) == 1 && a == 0x130);

    check("disable", hc_mmio_write(HC_CTRL, 0) == 0);
    check("run_disabled", hc_run(4) == 0);
    check("submit_disabled2", hc_submit(0x100, 8) == -HC_EINVAL);
    check("doorbell_disabled", hc_mmio_write(HC_DOORBELL, 1) == 0);
    check("enable3", hc_mmio_write(HC_CTRL, HC_CTRL_ENABLE) == 0);
    check("run_resume_empty", hc_run(4) == 0);

    check("submit_len0", hc_submit(0x100, 0) == -HC_EINVAL);
    check("submit_window", hc_submit(0x1000, 1) == -HC_EINVAL);
    check("submit_cross", hc_submit(0x0FFF, 2) == -HC_EINVAL);
    check("submit_overflow", hc_submit(0xFFFFFFF0u, 0x20) == -HC_EINVAL);
    check("submit_good", hc_submit(0x100, 1) == 0);
    check("pop_null_a", hc_pop(NULL, &s) == -HC_EINVAL);
    check("pop_null_s", hc_pop(&a, NULL) == -HC_EINVAL);
    check("run_zero", hc_run(0) == 0);
    check("reset_pending", hc_mmio_write(HC_CTRL, HC_CTRL_RESET) == 0);
    check("pop_after_reset", hc_pop(&a, &s) == 0);

    printf("%d/%d PROBE CHECK(S) FAILED\n", failures, checks);
    return failures ? 1 : 0;
}
