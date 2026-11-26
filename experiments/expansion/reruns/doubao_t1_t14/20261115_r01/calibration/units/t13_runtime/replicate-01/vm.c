#include "vm.h"

#include <string.h>

#define VM_OP_LI   1
#define VM_OP_ADD  2
#define VM_OP_SUB  3
#define VM_OP_AND  4
#define VM_OP_OR   5
#define VM_OP_LD   6
#define VM_OP_ST   7
#define VM_OP_BEQZ 8
#define VM_OP_JMP  9
#define VM_OP_HALT 10

static int trap(vm_result *res, int code, uint32_t pc, uint32_t steps,
                const uint32_t regs[8]) {
    res->code = code;
    res->pc = pc;
    res->steps = steps;
    memcpy(res->regs, regs, sizeof res->regs);
    return -code;
}

static int target_ok(int64_t target, size_t len) {
    return target >= 0 && (uint64_t)target + 4 <= len && (target % 4) == 0;
}

int vm_run(const unsigned char *code, size_t len, unsigned char *mem,
           size_t mem_len, unsigned max_steps, vm_result *res) {
    uint32_t regs[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    uint32_t pc = 0;
    uint32_t steps = 0;

    if (res == NULL) return -VM_EINVAL;
    res->code = VM_EINVAL;
    res->pc = 0;
    res->steps = 0;
    memset(res->regs, 0, sizeof res->regs);
    if (code == NULL || len == 0 || len % 4 != 0) return -VM_EINVAL;
    if (mem == NULL && mem_len != 0) return -VM_EINVAL;

    for (;;) {
        if (steps >= max_steps) return trap(res, VM_ESTEP, pc, steps, regs);
        if ((size_t)pc + 4 > len) return trap(res, VM_EFAULT, pc, steps, regs);
        unsigned op = code[pc];
        unsigned rd = code[pc + 1];
        unsigned rs = code[pc + 2];
        int8_t imm8 = (int8_t)(code[pc + 3]);
        uint32_t next = pc + 4;

        steps++;
        switch (op) {
        case VM_OP_LI:
            if (rd > 7) return trap(res, VM_EBADREG, pc, steps, regs);
            regs[rd] = (uint32_t)(uint8_t)code[pc + 3];
            break;
        case VM_OP_ADD:
            if (rd > 7 || rs > 7) return trap(res, VM_EBADREG, pc, steps, regs);
            regs[rd] = regs[rd] + regs[rs];
            break;
        case VM_OP_SUB:
            if (rd > 7 || rs > 7) return trap(res, VM_EBADREG, pc, steps, regs);
            regs[rd] = regs[rd] - regs[rs];
            break;
        case VM_OP_AND:
            if (rd > 7 || rs > 7) return trap(res, VM_EBADREG, pc, steps, regs);
            regs[rd] = regs[rd] & regs[rs];
            break;
        case VM_OP_OR:
            if (rd > 7 || rs > 7) return trap(res, VM_EBADREG, pc, steps, regs);
            regs[rd] = regs[rd] | regs[rs];
            break;
        case VM_OP_LD:
            if (rd > 7) return trap(res, VM_EBADREG, pc, steps, regs);
            if ((size_t)code[pc + 3] >= mem_len) return trap(res, VM_EFAULT, pc, steps, regs);
            regs[rd] = mem[code[pc + 3]];
            break;
        case VM_OP_ST:
            if (rd > 7) return trap(res, VM_EBADREG, pc, steps, regs);
            if ((size_t)code[pc + 3] >= mem_len) return trap(res, VM_EFAULT, pc, steps, regs);
            mem[code[pc + 3]] = (unsigned char)(regs[rd] & 0xFFu);
            break;
        case VM_OP_BEQZ: {
            if (rd > 7) return trap(res, VM_EBADREG, pc, steps, regs);
            if (regs[rd] == 0) {
                int64_t t = (int64_t)pc + 4 + (int64_t)imm8 * 4;
                if (!target_ok(t, len)) return trap(res, VM_EFAULT, pc, steps, regs);
                next = (uint32_t)t;
            }
            break;
        }
        case VM_OP_JMP: {
            int64_t t = (int64_t)pc + 4 + (int64_t)imm8 * 4;
            if (!target_ok(t, len)) return trap(res, VM_EFAULT, pc, steps, regs);
            next = (uint32_t)t;
            break;
        }
        case VM_OP_HALT:
            res->code = VM_OK;
            res->pc = next;
            res->steps = steps;
            memcpy(res->regs, regs, sizeof res->regs);
            return 0;
        default:
            return trap(res, VM_EBADOP, pc, steps, regs);
        }
        pc = next;
    }
}
