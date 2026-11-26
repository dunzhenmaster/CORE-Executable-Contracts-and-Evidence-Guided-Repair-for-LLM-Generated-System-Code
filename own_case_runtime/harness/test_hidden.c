#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../task/vm.h"

static char why[200];
static int fail(const char *m) { snprintf(why, sizeof why, "%s", m); return 0; }
#define CHECK(c, m) do { if (!(c)) return fail(m); } while (0)

static int test_arithmetic_and_halt(void) {
    unsigned char code[] = {
        1, 0, 0, 3, 1, 1, 0, 5, 2, 2, 0, 0, 3, 0, 1, 0, 4, 3, 0, 0, 5, 4, 0, 0, 10, 0, 0, 0,
    };
    unsigned char mem[1] = {0};
    vm_result r;
    CHECK(vm_run(code, sizeof code, mem, 0, 20, &r) == 0, "halt");
    CHECK(r.code == VM_OK && r.steps == 7 && r.pc == sizeof code, "metadata");
    CHECK(r.regs[0] == 0xFFFFFFFEu, "sub wrap");
    CHECK(r.regs[1] == 5 && r.regs[2] == 3, "add");
    CHECK(r.regs[3] == 0 && r.regs[4] == 0xFFFFFFFEu, "and/or");
    return 1;
}

static int test_memory_and_bounds(void) {
    unsigned char code[] = {
        1, 0, 0, 0xAB, 7, 0, 0, 3, 6, 1, 0, 3, 10, 0, 0, 0,
    };
    unsigned char mem[4] = {0, 0, 0, 0};
    vm_result r;
    CHECK(vm_run(code, sizeof code, mem, sizeof mem, 10, &r) == 0, "memory run");
    CHECK(mem[3] == 0xAB && r.regs[1] == 0xAB, "st/ld");
    {
        unsigned char c2[] = {7, 0, 0, 4, 10, 0, 0, 0};
        CHECK(vm_run(c2, sizeof c2, mem, 4, 10, &r) == -VM_EFAULT, "st at mem_len accepted");
        CHECK(r.code == VM_EFAULT && r.pc == 0 && r.steps == 1, "mem fault metadata");
    }
    {
        unsigned char c3[] = {1, 0, 0, 0xAB, 7, 0, 0, 3, 7, 0, 0, 4, 10, 0, 0, 0};
        memset(mem, 0, sizeof mem);
        CHECK(vm_run(c3, sizeof c3, mem, 4, 10, &r) == -VM_EFAULT, "second st");
        CHECK(mem[3] == 0xAB, "prior side effect lost");
    }
    {
        unsigned char c4[] = {6, 0, 0, 0, 10, 0, 0, 0};
        CHECK(vm_run(c4, sizeof c4, NULL, 3, 10, &r) == -VM_EINVAL, "NULL mem with len");
        CHECK(vm_run(c4, sizeof c4, NULL, 0, 10, &r) == -VM_EFAULT, "ld with empty mem");
    }
    return 1;
}

static int test_control_flow(void) {
    unsigned char jf[] = {9, 0, 0, 1, 0xFF, 0, 0, 0, 1, 0, 0, 7, 10, 0, 0, 0};
    vm_result r;
    CHECK(vm_run(jf, sizeof jf, NULL, 0, 10, &r) == 0 && r.regs[0] == 7, "forward jmp");
    {
        unsigned char loop[] = {
            1, 0, 0, 3,        /* li r0, 3 */
            1, 1, 0, 1,        /* li r1, 1 */
            3, 0, 1, 0,        /* sub r0, r1 */
            8, 0, 0, 1,        /* beqz r0, done (pc12 -> pc20) */
            9, 0, 0, 0xFD,     /* jmp sub (pc16 -> pc8) */
            10, 0, 0, 0,       /* halt */
        };
        CHECK(vm_run(loop, sizeof loop, NULL, 0, 50, &r) == 0, "loop halt");
        CHECK(r.regs[0] == 0, "loop counter");
    }
    {
        unsigned char bad[] = {9, 0, 0, 100, 10, 0, 0, 0};
        CHECK(vm_run(bad, sizeof bad, NULL, 0, 10, &r) == -VM_EFAULT && r.steps == 1, "jmp out");
    }
    {
        unsigned char bad2[] = {8, 0, 0, -100, 10, 0, 0, 0};
        CHECK(vm_run(bad2, sizeof bad2, NULL, 0, 10, &r) == -VM_EFAULT, "beqz negative target");
    }
    return 1;
}

static int test_bad_code(void) {
    unsigned char code[] = {0, 0, 0, 0};
    unsigned char code2[] = {1, 8, 0, 1};
    unsigned char code3[] = {2, 0, 8, 0};
    unsigned char ok[] = {1, 0, 8, 5, 10, 0, 0, 0};
    vm_result r;
    CHECK(vm_run(NULL, 4, NULL, 0, 1, &r) == -VM_EINVAL, "NULL code");
    CHECK(vm_run(code, 0, NULL, 0, 1, &r) == -VM_EINVAL, "empty code");
    CHECK(vm_run(code, 3, NULL, 0, 1, &r) == -VM_EINVAL, "unaligned length");
    CHECK(vm_run(code, sizeof code, NULL, 0, 1, &r) == -VM_EBADOP, "opcode 0");
    CHECK(r.code == VM_EBADOP && r.pc == 0 && r.steps == 1, "badop metadata");
    CHECK(vm_run(code2, sizeof code2, NULL, 0, 2, &r) == -VM_EBADREG, "rd 8 in li");
    CHECK(vm_run(code3, sizeof code3, NULL, 0, 2, &r) == -VM_EBADREG, "rs 8 in add");
    CHECK(vm_run(ok, sizeof ok, NULL, 0, 3, &r) == 0 && r.regs[0] == 5, "unused rs not ignored");
    return 1;
}

static int test_step_budget(void) {
    unsigned char code[] = {1, 0, 0, 1, 10, 0, 0, 0};
    unsigned char loop[] = {9, 0, 0, 0xFF};  /* jmp self: pc0 + 4 - 4 = 0 */
    vm_result r;
    CHECK(vm_run(code, sizeof code, NULL, 0, 0, &r) == -VM_ESTEP, "max 0");
    CHECK(r.steps == 0 && r.pc == 0, "max 0 metadata");
    CHECK(vm_run(code, sizeof code, NULL, 0, 2, &r) == 0 && r.steps == 2, "exact halt");
    CHECK(vm_run(code, sizeof code, NULL, 0, 1, &r) == -VM_ESTEP, "one short");
    CHECK(r.steps == 1 && r.pc == 4 && r.regs[0] == 1, "short metadata");
    CHECK(vm_run(loop, sizeof loop, NULL, 0, 5, &r) == -VM_ESTEP, "loop estep");
    CHECK(r.steps == 5 && r.pc == 0, "loop estep metadata");
    return 1;
}

static int test_result_metadata(void) {
    unsigned char code[] = {1, 0, 0, 7, 10, 0, 0, 0};
    unsigned char bad[] = {0, 0, 0, 0};
    vm_result r;
    CHECK(vm_run(code, sizeof code, NULL, 0, 5, NULL) == -VM_EINVAL, "NULL res");
    CHECK(vm_run(NULL, 4, NULL, 0, 1, &r) == -VM_EINVAL && r.code == VM_EINVAL, "arg error res");
    CHECK(vm_run(bad, sizeof bad, NULL, 0, 5, &r) == -VM_EBADOP, "trap");
    CHECK(r.code == VM_EBADOP && r.steps == 1 && r.pc == 0, "trap fields");
    CHECK(r.regs[0] == 0, "regs not zeroed");
    CHECK(vm_run(code, sizeof code, NULL, 0, 5, &r) == 0 && r.code == VM_OK && r.pc == 8,
          "halt pc");
    return 1;
}

int main(void) {
    struct { const char *name; int (*fn)(void); } tests[] = {
        {"arithmetic_and_halt", test_arithmetic_and_halt},
        {"memory_and_bounds", test_memory_and_bounds},
        {"control_flow", test_control_flow},
        {"bad_code", test_bad_code},
        {"step_budget", test_step_budget},
        {"result_metadata", test_result_metadata},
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
