#include <stdint.h>
#include <stdio.h>

#include "hc.h"

int main(void) {
    uint32_t addr, status;

    if (hc_init() != 0) { fprintf(stderr, "FAIL: init\n"); return 1; }
    if (hc_mmio_write(HC_CTRL, HC_CTRL_ENABLE | HC_CTRL_IRQ_EN) != 0) {
        fprintf(stderr, "FAIL: enable\n"); return 1;
    }
    if (hc_submit(0x100, 16) != 0 || hc_submit(0x200, 32) != 0) {
        fprintf(stderr, "FAIL: submit\n"); return 1;
    }
    if (hc_mmio_write(HC_DOORBELL, 1) != 0) { fprintf(stderr, "FAIL: doorbell\n"); return 1; }
    if (hc_run(4) != 2) { fprintf(stderr, "FAIL: run\n"); return 1; }
    if (hc_pop(&addr, &status) != 1 || addr != 0x100 || status != 0) {
        fprintf(stderr, "FAIL: pop 1\n"); return 1;
    }
    if (hc_pop(&addr, &status) != 1 || addr != 0x200 || status != 0) {
        fprintf(stderr, "FAIL: pop 2\n"); return 1;
    }
    if (hc_pop(&addr, &status) != 0) { fprintf(stderr, "FAIL: pop empty\n"); return 1; }
    if (hc_mmio_read(HC_IRQ) != HC_IRQ_DONE) { fprintf(stderr, "FAIL: irq\n"); return 1; }
    if (hc_mmio_write(HC_IRQ, HC_IRQ_DONE) != 0 || hc_mmio_read(HC_IRQ) != 0) {
        fprintf(stderr, "FAIL: irq clear\n"); return 1;
    }
    if (hc_mmio_write(HC_CTRL, HC_CTRL_RESET) != 0) { fprintf(stderr, "FAIL: reset\n"); return 1; }
    if (hc_mmio_read(HC_CTRL) != 0) { fprintf(stderr, "FAIL: ctrl after reset\n"); return 1; }
    printf("VISIBLE TESTS PASSED\n");
    return 0;
}
