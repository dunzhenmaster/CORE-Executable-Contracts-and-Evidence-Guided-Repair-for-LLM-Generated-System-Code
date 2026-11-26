#include "vm.h"

/*
 * Tiny bytecode VM. All state (registers, pc, step counter) is local to the
 * call: no allocation, no I/O, no globals.
 *
 * Instruction layout (4 bytes): [opcode, rd, rs, imm]
 * Each fetched instruction counts as one step, including one that traps and
 * including halt. A step-budget trap is raised before fetching, so steps can
 * never exceed max_steps.
 */

enum {
    OP_LI   = 1,
    OP_ADD  = 2,
    OP_SUB  = 3,
    OP_AND  = 4,
    OP_OR   = 5,
    OP_LD   = 6,
    OP_ST   = 7,
    OP_BEQZ = 8,
    OP_JMP  = 9,
    OP_HALT = 10
};

static int finish(vm_result *res, int code, uint32_t pc, uint32_t steps,
                  const uint32_t regs[8]) {
    res->code = code;
    res->pc = pc;
    res->steps = steps;
    for (int i = 0; i < 8; i++) {
        res->regs[i] = regs[i];
    }
    return -code;
}

int vm_run(const unsigned char *code, size_t len, unsigned char *mem,
           size_t mem_len, unsigned max_steps, vm_result *res) {
    if (res == NULL) {
        /* Nowhere to report the trap; contract says res must not be NULL. */
        return -VM_EINVAL;
    }

    uint32_t regs[8] = {0};
    uint32_t pc = 0;
    uint32_t steps = 0;

    if (code == NULL || len == 0u || (len % 4u) != 0u ||
        (mem == NULL && mem_len != 0u)) {
        return finish(res, VM_EINVAL, 0u, 0u, regs);
    }

    for (;;) {
        /* Budget is checked before fetching: at most max_steps execute. */
        if (steps >= max_steps) {
            return finish(res, VM_ESTEP, pc, steps, regs);
        }
        /* Falling through the end of the code is a faulting fetch. */
        if ((size_t)pc + 4u > len) {
            return finish(res, VM_EFAULT, pc, steps, regs);
        }

        const unsigned char op   = code[pc];
        const unsigned char rd   = code[pc + 1u];
        const unsigned char rs   = code[pc + 2u];
        const unsigned char imm  = code[pc + 3u];
        const int8_t simm = (int8_t)imm;

        steps++;

        switch (op) {
        case OP_LI:
            if (rd >= 8u) {
                return finish(res, VM_EBADREG, pc, steps, regs);
            }
            regs[rd] = (uint32_t)imm; /* zero-extended */
            pc += 4u;
            break;

        case OP_ADD:
        case OP_SUB:
        case OP_AND:
        case OP_OR:
            if (rd >= 8u || rs >= 8u) {
                return finish(res, VM_EBADREG, pc, steps, regs);
            }
            switch (op) {
            case OP_ADD: regs[rd] = regs[rd] + regs[rs]; break;
            case OP_SUB: regs[rd] = regs[rd] - regs[rs]; break;
            case OP_AND: regs[rd] = regs[rd] & regs[rs]; break;
            default:     regs[rd] = regs[rd] | regs[rs]; break;
            }
            pc += 4u;
            break;

        case OP_LD:
            if (rd >= 8u) {
                return finish(res, VM_EBADREG, pc, steps, regs);
            }
            if ((size_t)imm >= mem_len) {
                return finish(res, VM_EFAULT, pc, steps, regs);
            }
            regs[rd] = (uint32_t)mem[imm]; /* byte, zero-extended */
            pc += 4u;
            break;

        case OP_ST:
            if (rd >= 8u) {
                return finish(res, VM_EBADREG, pc, steps, regs);
            }
            if ((size_t)imm >= mem_len) {
                return finish(res, VM_EFAULT, pc, steps, regs);
            }
            mem[imm] = (unsigned char)(regs[rd] & 0xFFu);
            pc += 4u;
            break;

        case OP_BEQZ:
            if (rd >= 8u) {
                return finish(res, VM_EBADREG, pc, steps, regs);
            }
            if (regs[rd] == 0u) {
                const long target = (long)pc + 4L + (long)simm * 4L;
                if (target < 0L || (size_t)target >= len) {
                    return finish(res, VM_EFAULT, pc, steps, regs);
                }
                pc = (uint32_t)target;
            } else {
                pc += 4u;
            }
            break;

        case OP_JMP: {
            const long target = (long)pc + 4L + (long)simm * 4L;
            if (target < 0L || (size_t)target >= len) {
                return finish(res, VM_EFAULT, pc, steps, regs);
            }
            pc = (uint32_t)target;
            break;
        }

        case OP_HALT:
            pc += 4u; /* res->pc is the next instruction that would run */
            res->code = VM_OK;
            res->pc = pc;
            res->steps = steps;
            for (int i = 0; i < 8; i++) {
                res->regs[i] = regs[i];
            }
            return 0;

        default:
            return finish(res, VM_EBADOP, pc, steps, regs);
        }
    }
}
