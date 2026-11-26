#include "vm.h"

#include <stddef.h>
#include <stdint.h>

#define VM_NUM_REGS 8

enum {
    VM_OP_LI = 1,
    VM_OP_ADD = 2,
    VM_OP_SUB = 3,
    VM_OP_AND = 4,
    VM_OP_OR = 5,
    VM_OP_LD = 6,
    VM_OP_ST = 7,
    VM_OP_BEQZ = 8,
    VM_OP_JMP = 9,
    VM_OP_HALT = 10
};

static void vm_fill(vm_result *res, int code, uint32_t pc, uint32_t steps,
                    const uint32_t regs[VM_NUM_REGS])
{
    int i;

    res->code = code;
    res->pc = pc;
    res->steps = steps;
    for (i = 0; i < VM_NUM_REGS; i++) {
        res->regs[i] = regs[i];
    }
}

/* Sign-extend the 8-bit immediate used by branches. */
static int32_t vm_sext8(unsigned imm)
{
    return (imm & 0x80u) ? (int32_t)imm - 256 : (int32_t)imm;
}

/*
 * Compute a branch target. Returns VM_OK and stores the target in *out_pc,
 * or VM_EFAULT when the target would fall outside the code.
 */
static int vm_branch_target(uint32_t pc, unsigned imm, size_t len,
                            uint32_t *out_pc)
{
    int64_t target = (int64_t)pc + 4 + (int64_t)vm_sext8(imm) * 4;

    if (target < 0 || target > (int64_t)len - 4) {
        return VM_EFAULT;
    }
    *out_pc = (uint32_t)target;
    return VM_OK;
}

int vm_run(const unsigned char *code, size_t len, unsigned char *mem,
           size_t mem_len, unsigned max_steps, vm_result *res)
{
    uint32_t regs[VM_NUM_REGS] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u };
    uint32_t pc = 0;
    uint32_t steps = 0;

    if (res == NULL) {
        return -VM_EINVAL;
    }

    /* Validate arguments: code must be a positive multiple of 4 bytes and
       mem may be NULL only when mem_len is 0. */
    if (code == NULL || len == 0 || (len % 4u) != 0 ||
        len > (size_t)UINT32_MAX || (mem == NULL && mem_len != 0)) {
        vm_fill(res, VM_EINVAL, 0, 0, regs);
        return -VM_EINVAL;
    }

    for (;;) {
        unsigned op, rd, rs, imm;
        uint32_t next_pc;
        int trap = VM_OK;

        if (steps >= max_steps) {
            vm_fill(res, VM_ESTEP, pc, steps, regs);
            return -VM_ESTEP;
        }

        /* Defensive instruction-fetch bounds check (pc is always aligned). */
        if ((size_t)pc > len - 4) {
            vm_fill(res, VM_EFAULT, pc, steps, regs);
            return -VM_EFAULT;
        }

        op = code[pc];
        rd = code[pc + 1];
        rs = code[pc + 2];
        imm = code[pc + 3];
        next_pc = pc + 4;

        switch (op) {
        case VM_OP_LI:
            if (rd >= VM_NUM_REGS) {
                trap = VM_EBADREG;
                break;
            }
            regs[rd] = imm;
            break;
        case VM_OP_ADD:
            if (rd >= VM_NUM_REGS || rs >= VM_NUM_REGS) {
                trap = VM_EBADREG;
                break;
            }
            regs[rd] = regs[rd] + regs[rs];
            break;
        case VM_OP_SUB:
            if (rd >= VM_NUM_REGS || rs >= VM_NUM_REGS) {
                trap = VM_EBADREG;
                break;
            }
            regs[rd] = regs[rd] - regs[rs];
            break;
        case VM_OP_AND:
            if (rd >= VM_NUM_REGS || rs >= VM_NUM_REGS) {
                trap = VM_EBADREG;
                break;
            }
            regs[rd] = regs[rd] & regs[rs];
            break;
        case VM_OP_OR:
            if (rd >= VM_NUM_REGS || rs >= VM_NUM_REGS) {
                trap = VM_EBADREG;
                break;
            }
            regs[rd] = regs[rd] | regs[rs];
            break;
        case VM_OP_LD:
            if (rd >= VM_NUM_REGS) {
                trap = VM_EBADREG;
                break;
            }
            if ((size_t)imm >= mem_len) {
                trap = VM_EFAULT;
                break;
            }
            regs[rd] = mem[imm];
            break;
        case VM_OP_ST:
            if (rd >= VM_NUM_REGS) {
                trap = VM_EBADREG;
                break;
            }
            if ((size_t)imm >= mem_len) {
                trap = VM_EFAULT;
                break;
            }
            mem[imm] = (unsigned char)(regs[rd] & 0xFFu);
            break;
        case VM_OP_BEQZ:
            if (rd >= VM_NUM_REGS) {
                trap = VM_EBADREG;
                break;
            }
            if (regs[rd] == 0) {
                trap = vm_branch_target(pc, imm, len, &next_pc);
            }
            break;
        case VM_OP_JMP:
            trap = vm_branch_target(pc, imm, len, &next_pc);
            break;
        case VM_OP_HALT:
            vm_fill(res, VM_OK, pc + 4, steps + 1, regs);
            return 0;
        default:
            trap = VM_EBADOP;
            break;
        }

        if (trap != VM_OK) {
            vm_fill(res, trap, pc, steps, regs);
            return -trap;
        }

        steps++;
        pc = next_pc;
    }
}
