#include <stdint.h>
#include <stdio.h>

#include "../task/hc.h"

static char why[200];
static int fail(const char *m) { snprintf(why, sizeof why, "%s", m); return 0; }
#define CHECK(c, m) do { if (!(c)) return fail(m); } while (0)

static int enable_irq(void) {
    CHECK(hc_init() == 0, "init");
    CHECK(hc_mmio_write(HC_CTRL, HC_CTRL_ENABLE | HC_CTRL_IRQ_EN) == 0, "enable");
    return 1;
}

static int test_submit_and_doorbell(void) {
    uint32_t a, s;
    CHECK(hc_init() == 0, "init");
    CHECK(hc_submit(0x100, 16) == -HC_EINVAL, "submit while disabled accepted");
    CHECK(hc_mmio_write(HC_CTRL, HC_CTRL_ENABLE | HC_CTRL_IRQ_EN) == 0, "enable");
    CHECK(hc_submit(0x100, 16) == 0 && hc_submit(0x200, 32) == 0, "submit");
    CHECK(hc_run(8) == 0, "run without doorbell");
    CHECK(hc_pop(&a, &s) == 0, "completion without doorbell");
    CHECK(hc_mmio_write(HC_DOORBELL, 0xDEAD) == 0, "doorbell");
    CHECK(hc_run(8) == 2, "run after doorbell");
    CHECK(hc_pop(&a, &s) == 1 && a == 0x100 && s == 0, "first completion");
    CHECK(hc_pop(&a, &s) == 1 && a == 0x200 && s == 0, "second completion");
    CHECK(hc_pop(&a, &s) == 0, "extra completion");
    CHECK(hc_mmio_read(HC_IRQ) == HC_IRQ_DONE, "IRQ not raised");
    CHECK(((hc_mmio_read(HC_STATUS) >> 16) & 0xFF) == 2, "done count");
    CHECK((hc_mmio_read(HC_STATUS) & HC_STATUS_BUSY) == 0, "busy after drain");
    CHECK(hc_mmio_write(HC_IRQ, HC_IRQ_DONE) == 0 && hc_mmio_read(HC_IRQ) == 0, "IRQ W1C");
    return 1;
}

static int test_ring_and_cq_pressure(void) {
    uint32_t a, s;
    CHECK(enable_irq(), "enable");
    for (uint32_t i = 0; i < 4; i++) CHECK(hc_submit(0x100 + i * 0x10, 8) == 0, "fill ring");
    CHECK(hc_submit(0x200, 8) == -HC_EBUSY, "ring overflow accepted");
    CHECK(hc_mmio_write(HC_DOORBELL, 1) == 0, "doorbell");
    CHECK(hc_run(2) == 2, "first two");
    CHECK(hc_submit(0x300, 8) == 0, "ring slot not freed");
    CHECK(hc_run(8) == 2, "CQ full should complete exactly two more");
    CHECK(hc_run(8) == 0, "CQ full consumed a descriptor");
    CHECK(hc_pop(&a, &s) == 1 && a == 0x100, "pop order 1");
    CHECK(hc_run(8) == 1, "run did not resume after pop");
    CHECK(hc_pop(&a, &s) == 1 && a == 0x110, "pop order 2");
    CHECK(hc_pop(&a, &s) == 1 && a == 0x120, "pop order 3");
    CHECK(hc_pop(&a, &s) == 1 && a == 0x130, "pop order 4");
    CHECK(hc_pop(&a, &s) == 1 && a == 0x300, "pop order 5");
    CHECK(hc_pop(&a, &s) == 0, "extra completion");
    return 1;
}

static int test_reset_lifecycle(void) {
    uint32_t a, s;
    CHECK(enable_irq(), "enable");
    CHECK(hc_submit(0x100, 8) == 0, "submit 1");
    CHECK(hc_submit(0x200, 8) == 0, "submit 2");
    CHECK(hc_mmio_write(HC_DOORBELL, 1) == 0, "doorbell");
    CHECK(hc_run(1) == 1, "partial run");
    CHECK(hc_mmio_write(HC_CTRL, HC_CTRL_RESET | HC_CTRL_ENABLE) == 0, "reset");
    CHECK(hc_mmio_read(HC_CTRL) == 0, "reset did not disable");
    CHECK(hc_mmio_read(HC_STATUS) == 0, "reset kept status");
    CHECK(hc_pop(&a, &s) == 0, "reset kept a completion");
    CHECK(hc_submit(0x100, 8) == -HC_EINVAL, "submit after reset accepted");
    CHECK(hc_mmio_write(HC_CTRL, HC_CTRL_ENABLE) == 0, "re-enable");
    CHECK(hc_run(8) == 0, "reset kept pending");
    CHECK(hc_mmio_write(HC_DOORBELL, 1) == 0, "doorbell empty");
    CHECK(hc_run(8) == 0, "doorbell with empty ring completed something");
    CHECK(hc_submit(0x300, 8) == 0, "submit after reset");
    CHECK(hc_mmio_write(HC_DOORBELL, 1) == 0, "doorbell2");
    CHECK(hc_run(1) == 1, "run after reset");
    return 1;
}

static int test_mmio_semantics(void) {
    uint32_t a, s;
    CHECK(enable_irq(), "enable");
    CHECK(hc_mmio_write(HC_STATUS, 0xFFFFFFFFu) == 0, "status write");
    CHECK(hc_mmio_read(HC_STATUS) == 0, "status write took effect");
    CHECK(hc_mmio_write(0x40, 123) == 0 && hc_mmio_read(0x40) == 0, "unknown offset");
    CHECK(hc_mmio_read(HC_DOORBELL) == 0, "doorbell reads nonzero");
    CHECK(hc_submit(0x100, 8) == 0, "submit");
    CHECK(hc_mmio_write(HC_DOORBELL, 1) == 0, "doorbell");
    CHECK(hc_run(1) == 1, "run");
    CHECK(hc_mmio_read(HC_IRQ) == HC_IRQ_DONE, "irq not set");
    CHECK(hc_mmio_write(HC_IRQ, 0x2) == 0 && hc_mmio_read(HC_IRQ) == HC_IRQ_DONE, "non-W1C write cleared irq");
    CHECK(hc_mmio_write(HC_IRQ, HC_IRQ_DONE) == 0 && hc_mmio_read(HC_IRQ) == 0, "W1C failed");
    CHECK(hc_pop(&a, &s) == 1 && a == 0x100 && s == 0, "first completion");
    CHECK(hc_mmio_write(HC_CTRL, HC_CTRL_ENABLE) == 0, "clear irq_en");
    CHECK(hc_submit(0x200, 8) == 0, "submit 2");
    CHECK(hc_mmio_write(HC_DOORBELL, 1) == 0, "doorbell 2");
    CHECK(hc_run(1) == 1, "second run");
    CHECK(hc_mmio_read(HC_IRQ) == 0, "irq raised with irq_en clear");
    CHECK(hc_pop(&a, &s) == 1 && a == 0x200, "second completion");
    return 1;
}

static int test_disable_resume(void) {
    uint32_t a, s;
    CHECK(enable_irq(), "enable");
    CHECK(hc_submit(0x100, 8) == 0, "submit");
    CHECK(hc_mmio_write(HC_DOORBELL, 1) == 0, "doorbell");
    CHECK(hc_mmio_write(HC_CTRL, 0) == 0, "disable");
    CHECK(hc_run(4) == 0, "run while disabled completed something");
    CHECK(hc_submit(0x200, 8) == -HC_EINVAL, "submit while disabled accepted");
    CHECK(hc_mmio_write(HC_DOORBELL, 1) == 0, "doorbell while disabled");
    CHECK(hc_mmio_write(HC_CTRL, HC_CTRL_ENABLE) == 0, "re-enable");
    CHECK(hc_run(4) == 1, "disable did not retain ring/pending");
    CHECK(hc_pop(&a, &s) == 1 && a == 0x100, "completion after resume");
    return 1;
}

static int test_submit_validation_and_atomicity(void) {
    uint32_t a, s;
    CHECK(hc_init() == 0, "init");
    CHECK(hc_submit(0x100, 8) == -HC_EINVAL, "disabled submit");
    CHECK(hc_mmio_write(HC_CTRL, HC_CTRL_ENABLE) == 0, "enable");
    CHECK(hc_submit(0x1000, 1) == -HC_EINVAL, "addr at window edge");
    CHECK(hc_submit(0x0FFF, 2) == -HC_EINVAL, "range crosses window");
    CHECK(hc_submit(0xFFFFFFF0u, 0x20) == -HC_EINVAL, "uint32 overflow accepted");
    CHECK(hc_submit(0x100, 0) == -HC_EINVAL, "zero length accepted");
    CHECK(hc_submit(0x100, 16) == 0, "valid submit");
    CHECK(hc_pop(NULL, &s) == -HC_EINVAL, "pop NULL addr accepted");
    CHECK(hc_pop(&a, NULL) == -HC_EINVAL, "pop NULL status accepted");
    CHECK(hc_run(0) == 0, "run(0)");
    CHECK(hc_mmio_write(HC_DOORBELL, 1) == 0, "doorbell");
    CHECK(hc_mmio_write(HC_CTRL, HC_CTRL_RESET) == 0, "reset with pending");
    CHECK(hc_pop(&a, &s) == 0, "reset kept completion");
    CHECK(hc_mmio_write(HC_CTRL, HC_CTRL_ENABLE) == 0, "enable2");
    CHECK(hc_run(4) == 0, "reset kept pending descriptor");
    return 1;
}

int main(void) {
    struct { const char *name; int (*fn)(void); } tests[] = {
        {"submit_and_doorbell", test_submit_and_doorbell},
        {"ring_and_cq_pressure", test_ring_and_cq_pressure},
        {"reset_lifecycle", test_reset_lifecycle},
        {"mmio_semantics", test_mmio_semantics},
        {"disable_resume", test_disable_resume},
        {"submit_validation_and_atomicity", test_submit_validation_and_atomicity},
    };
    int failed = 0;
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        why[0] = '\0';
        if (tests[i].fn()) printf("[PASS] %s\n", tests[i].name);
        else { printf("[FAIL] %s: %s\n", tests[i].name, why[0] ? why : "unknown"); failed++; }
    }
    if (failed) { printf("%d HIDDEN TEST(S) FAILED\n", failed); return 1; }
    printf("ALL HIDDEN TESTS PASSED\n");
    return 0;
}
