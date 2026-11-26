/* Tiny bytecode virtual machine.  Single-file implementation of vm.h.
 *
 * Isolation rules honoured here: no dynamic allocation, no threads, no
 * signals/atomics/barriers, no host file I/O.  All execution state lives in
 * this function's frame (registers, pc, step counter).
 */

#include "vm.h"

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

static void fill_result(vm_result *res, int code, uint32_t pc, uint32_t steps,
                        const uint32_t *regs)
{
    int i;

    res->code = code;
    res->pc = pc;
    res->steps = steps;
    for (i = 0; i < 8; ++i)
        res->regs[i] = regs[i];
}

int vm_run(const unsigned char *code, size_t len, unsigned char *mem,
           size_t mem_len, unsigned max_steps, vm_result *res)
{
    uint32_t regs[8] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u };
    uint32_t pc = 0u;
    uint32_t steps = 0u;
    int rc = VM_OK;

    if (res == NULL)
        return -VM_EINVAL;

    if (code == NULL || len == 0u || (len % 4u) != 0u ||
        (mem == NULL && mem_len != 0u)) {
        fill_result(res, VM_EINVAL, 0u, 0u, regs);
        return -VM_EINVAL;
    }

    for (;;) {
        unsigned op, rd, rs, imm;

        if (steps >= max_steps) {
            /* Budget exhausted: pc still addresses the instruction that
             * would have run next. */
            rc = VM_ESTEP;
            break;
        }
        if ((size_t)pc >= len) {
            /* The instruction pointer left the code window. */
            rc = VM_EFAULT;
            break;
        }

        op = (unsigned)code[pc];
        rd = (unsigned)code[pc + 1u];
        rs = (unsigned)code[pc + 2u];
        imm = (unsigned)code[pc + 3u];

        /* A fetched instruction counts as a step, halt included.  On a trap
         * the pc stays on the faulting instruction. */
        steps += 1u;

        switch (op) {
        case OP_LI:
            if (rd >= 8u) {
                rc = VM_EBADREG;
                goto out;
            }
            regs[rd] = (uint32_t)imm;
            pc += 4u;
            break;

        case OP_ADD:
            if (rd >= 8u || rs >= 8u) {
                rc = VM_EBADREG;
                goto out;
            }
            regs[rd] = regs[rd] + regs[rs];
            pc += 4u;
            break;

        case OP_SUB:
            if (rd >= 8u || rs >= 8u) {
                rc = VM_EBADREG;
                goto out;
            }
            regs[rd] = regs[rd] - regs[rs];
            pc += 4u;
            break;

        case OP_AND:
            if (rd >= 8u || rs >= 8u) {
                rc = VM_EBADREG;
                goto out;
            }
            regs[rd] = regs[rd] & regs[rs];
            pc += 4u;
            break;

        case OP_OR:
            if (rd >= 8u || rs >= 8u) {
                rc = VM_EBADREG;
                goto out;
            }
            regs[rd] = regs[rd] | regs[rs];
            pc += 4u;
            break;

        case OP_LD:
            if (rd >= 8u) {
                rc = VM_EBADREG;
                goto out;
            }
            if ((size_t)imm >= mem_len) {
                rc = VM_EFAULT;
                goto out;
            }
            regs[rd] = (uint32_t)mem[imm];
            pc += 4u;
            break;

        case OP_ST:
            if (rd >= 8u) {
                rc = VM_EBADREG;
                goto out;
            }
            if ((size_t)imm >= mem_len) {
                rc = VM_EFAULT;
                goto out;
            }
            mem[imm] = (unsigned char)(regs[rd] & 0xFFu);
            pc += 4u;
            break;

        case OP_BEQZ: {
            int64_t target;

            if (rd >= 8u) {
                rc = VM_EBADREG;
                goto out;
            }
            if (regs[rd] != 0u) {
                pc += 4u;
                break;
            }
            target = (int64_t)pc + 4 +
                     (int64_t)(int8_t)imm * 4;
            if (target < 0 || (uint64_t)target >= (uint64_t)len) {
                rc = VM_EFAULT;
                goto out;
            }
            pc = (uint32_t)target;
            break;
        }

        case OP_JMP: {
            int64_t target;

            target = (int64_t)pc + 4 +
                     (int64_t)(int8_t)imm * 4;
            if (target < 0 || (uint64_t)target >= (uint64_t)len) {
                rc = VM_EFAULT;
                goto out;
            }
            pc = (uint32_t)target;
            break;
        }

        case OP_HALT:
            /* Stop successfully; pc points at the halt instruction. */
            goto out;

        default:
            rc = VM_EBADOP;
            goto out;
        }
    }

out:
    fill_result(res, rc, pc, steps, regs);
    return (rc == VM_OK) ? 0 : -rc;
}
