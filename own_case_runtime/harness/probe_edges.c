#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../task/vm.h"

static int failures, checks;
static void check(const char *n, int c) { checks++; printf("%s %s\n", c ? "PASS" : "FAIL", n); if (!c) failures++; }

int main(void) {
    vm_result r;
    unsigned char mem[4] = {0, 0, 0, 0};
    unsigned char li[] = {1, 0, 0, 7, 10, 0, 0, 0};
    unsigned char st[] = {1, 0, 0, 0xAB, 7, 0, 0, 2, 6, 1, 0, 2, 10, 0, 0, 0};
    unsigned char jf[] = {9, 0, 0, 1, 0xFF, 0, 0, 0, 1, 0, 0, 9, 10, 0, 0, 0};
    unsigned char loop[] = {1,0,0,2, 1,1,0,1, 3,0,1,0, 8,0,0,1, 9,0,0,0xFD, 10,0,0,0};
    unsigned char self[] = {9, 0, 0, 0xFF};

    check("init_args", vm_run(NULL, 4, NULL, 0, 1, &r) == -VM_EINVAL && r.code == VM_EINVAL);
    check("empty", vm_run(li, 0, NULL, 0, 1, &r) == -VM_EINVAL);
    check("unaligned", vm_run(li, 3, NULL, 0, 1, &r) == -VM_EINVAL);
    check("res_null", vm_run(li, sizeof li, NULL, 0, 1, NULL) == -VM_EINVAL);
    check("mem_null_len", vm_run(li, sizeof li, NULL, 3, 1, &r) == -VM_EINVAL);
    check("halt", vm_run(li, sizeof li, NULL, 0, 5, &r) == 0 && r.code == VM_OK);
    check("halt_steps", r.steps == 2 && r.pc == 8);
    check("li", r.regs[0] == 7);
    check("st_ld", vm_run(st, sizeof st, mem, sizeof mem, 5, &r) == 0 && mem[2] == 0xAB && r.regs[1] == 0xAB);
    check("mem_bound", vm_run((unsigned char[]){1,0,0,9,7,0,0,4,10,0,0,0}, 12, mem, 4, 5, &r) == -VM_EFAULT);
    check("mem_fault_pc", r.pc == 4 && r.steps == 2 && r.regs[0] == 9);
    check("prior_write", mem[2] == 0xAB);
    check("empty_mem_ld", vm_run((unsigned char[]){6,0,0,0,10,0,0,0}, 8, NULL, 0, 5, &r) == -VM_EFAULT);
    check("forward_jmp", vm_run(jf, sizeof jf, NULL, 0, 5, &r) == 0 && r.regs[0] == 9);
    check("loop", vm_run(loop, sizeof loop, NULL, 0, 30, &r) == 0 && r.regs[0] == 0);
    check("jmp_out", vm_run((unsigned char[]){9,0,0,100,10,0,0,0}, 8, NULL, 0, 5, &r) == -VM_EFAULT);
    check("beqz_neg", vm_run((unsigned char[]){8,0,0,-100,10,0,0,0}, 8, NULL, 0, 5, &r) == -VM_EFAULT);
    check("bad_op", vm_run((unsigned char[]){0,0,0,0}, 4, NULL, 0, 5, &r) == -VM_EBADOP);
    check("bad_op_meta", r.pc == 0 && r.steps == 1);
    check("rd8", vm_run((unsigned char[]){1,8,0,1}, 4, NULL, 0, 5, &r) == -VM_EBADREG);
    check("rs8", vm_run((unsigned char[]){2,0,8,0}, 4, NULL, 0, 5, &r) == -VM_EBADREG);
    check("unused_rs", vm_run((unsigned char[]){1,0,8,5,10,0,0,0}, 8, NULL, 0, 5, &r) == 0 && r.regs[0] == 5);
    check("step0", vm_run(li, sizeof li, NULL, 0, 0, &r) == -VM_ESTEP && r.steps == 0 && r.pc == 0);
    check("step_exact", vm_run(li, sizeof li, NULL, 0, 2, &r) == 0 && r.steps == 2);
    check("step_short", vm_run(li, sizeof li, NULL, 0, 1, &r) == -VM_ESTEP && r.steps == 1 && r.pc == 4);
    check("step_loop", vm_run(self, sizeof self, NULL, 0, 5, &r) == -VM_ESTEP && r.steps == 5 && r.pc == 0);
    check("trap_regs", vm_run((unsigned char[]){1,0,0,3,0,0,0,0}, 8, NULL, 0, 5, &r) == -VM_EBADOP && r.regs[0] == 3);
    check("halt_pc", vm_run(li, sizeof li, NULL, 0, 5, &r) == 0 && r.pc == 8);

    printf("%d/%d PROBE CHECK(S) FAILED\n", failures, checks);
    return failures ? 1 : 0;
}
