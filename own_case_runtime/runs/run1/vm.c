#include "vm.h"

/*
 * Tiny bytecode VM implementation.
 *
 * All state lives on the stack of vm_run(); no allocator, threads, signals,
 * atomics or host I/O are used.
 */

static void vm_fill(vm_result *res, int code, size_t pc, uint32_t steps,
                    const uint32_t regs[8]) {
    int i;
    res->code = code;
    res->pc = (uint32_t)pc;
    res->steps = steps;
    for (i = 0; i < 8; i++) {
        res->regs[i] = regs[i];
    }
}

int vm_run(const unsigned char *code, size_t len, unsigned char *mem,
           size_t mem_len, unsigned max_steps, vm_result *res) {
    uint32_t regs[8] = {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
    size_t pc = 0;
    uint32_t steps = 0;

    if (res == NULL) {
        return -VM_EINVAL;
    }
    vm_fill(res, VM_EINVAL, 0, 0, regs);

    if (code == NULL || len == 0 || (len % 4) != 0) {
        return -VM_EINVAL;
    }
    if (mem == NULL && mem_len != 0) {
        return -VM_EINVAL;
    }

    for (;;) {
        unsigned op, rd, rs, imm;
        int64_t target;
        size_t npc;

        /* Step budget: at most max_steps instructions may execute. */
        if (steps >= max_steps) {
            vm_fill(res, VM_ESTEP, pc, steps, regs);
            return -VM_ESTEP;
        }

        /* Fetch: pc must identify a full instruction inside the code. */
        if (pc > len || len - pc < 4) {
            vm_fill(res, VM_EFAULT, pc, steps, regs);
            return -VM_EFAULT;
        }

        op = code[pc];
        rd = code[pc + 1];
        rs = code[pc + 2];
        imm = code[pc + 3];

        switch (op) {
        case 1: /* li rd, imm */
            if (rd > 7) {
                vm_fill(res, VM_EBADREG, pc, steps, regs);
                return -VM_EBADREG;
            }
            regs[rd] = (uint32_t)imm;
            pc += 4;
            break;

        case 2: /* add rd, rs */
            if (rd > 7 || rs > 7) {
                vm_fill(res, VM_EBADREG, pc, steps, regs);
                return -VM_EBADREG;
            }
            regs[rd] = regs[rd] + regs[rs];
            pc += 4;
            break;

        case 3: /* sub rd, rs */
            if (rd > 7 || rs > 7) {
                vm_fill(res, VM_EBADREG, pc, steps, regs);
                return -VM_EBADREG;
            }
            regs[rd] = regs[rd] - regs[rs];
            pc += 4;
            break;

        case 4: /* and rd, rs */
            if (rd > 7 || rs > 7) {
                vm_fill(res, VM_EBADREG, pc, steps, regs);
                return -VM_EBADREG;
            }
            regs[rd] = regs[rd] & regs[rs];
            pc += 4;
            break;

        case 5: /* or rd, rs */
            if (rd > 7 || rs > 7) {
                vm_fill(res, VM_EBADREG, pc, steps, regs);
                return -VM_EBADREG;
            }
            regs[rd] = regs[rd] | regs[rs];
            pc += 4;
            break;

        case 6: /* ld rd, [imm] */
            if (rd > 7) {
                vm_fill(res, VM_EBADREG, pc, steps, regs);
                return -VM_EBADREG;
            }
            if ((size_t)imm >= mem_len) {
                vm_fill(res, VM_EFAULT, pc, steps, regs);
                return -VM_EFAULT;
            }
            regs[rd] = (uint32_t)mem[imm];
            pc += 4;
            break;

        case 7: /* st rd, [imm] */
            if (rd > 7) {
                vm_fill(res, VM_EBADREG, pc, steps, regs);
                return -VM_EBADREG;
            }
            if ((size_t)imm >= mem_len) {
                vm_fill(res, VM_EFAULT, pc, steps, regs);
                return -VM_EFAULT;
            }
            mem[imm] = (unsigned char)(regs[rd] & 0xFFu);
            pc += 4;
            break;

        case 8: /* beqz rd, imm */
            if (rd > 7) {
                vm_fill(res, VM_EBADREG, pc, steps, regs);
                return -VM_EBADREG;
            }
            if (regs[rd] == 0) {
                target = (int64_t)pc + 4 + (int64_t)(int8_t)imm * 4;
                if (target < 0 ||
                    (uint64_t)target + 4u > (uint64_t)len) {
                    vm_fill(res, VM_EFAULT, pc, steps, regs);
                    return -VM_EFAULT;
                }
                npc = (size_t)target;
                pc = npc;
            } else {
                pc += 4;
            }
            break;

        case 9: /* jmp imm */
            target = (int64_t)pc + 4 + (int64_t)(int8_t)imm * 4;
            if (target < 0 || (uint64_t)target + 4u > (uint64_t)len) {
                vm_fill(res, VM_EFAULT, pc, steps, regs);
                return -VM_EFAULT;
            }
            npc = (size_t)target;
            pc = npc;
            break;

        case 10: /* halt */
            steps++;
            vm_fill(res, VM_OK, pc + 4, steps, regs);
            return 0;

        default:
            vm_fill(res, VM_EBADOP, pc, steps, regs);
            return -VM_EBADOP;
        }

        steps++;
    }
}
