/*
 * vm.c - tiny deterministic bytecode virtual machine.
 *
 * Implements the API declared in vm.h. No dynamic memory, no threads, no
 * signals/atomics, no host I/O; all state lives on the stack of vm_run().
 */

#include "vm.h"

#include <stddef.h>
#include <stdint.h>

/* Opcodes. */
enum {
    VM_OP_LI   = 1,  /* li rd, imm       */
    VM_OP_ADD  = 2,  /* add rd, rs       */
    VM_OP_SUB  = 3,  /* sub rd, rs       */
    VM_OP_AND  = 4,  /* and rd, rs       */
    VM_OP_OR   = 5,  /* or rd, rs        */
    VM_OP_LD   = 6,  /* ld rd, [imm]     */
    VM_OP_ST   = 7,  /* st rd, [imm]     */
    VM_OP_BEQZ = 8,  /* beqz rd, imm     */
    VM_OP_JMP  = 9,  /* jmp imm          */
    VM_OP_HALT = 10  /* halt             */
};

#define VM_NREGS 8

/* Fill every field of a result structure. */
static void vm_fill_result(vm_result *res, int code, uint32_t pc,
                           uint32_t steps, const uint32_t regs[VM_NREGS])
{
    int i;

    res->code = code;
    res->pc = pc;
    res->steps = steps;
    for (i = 0; i < VM_NREGS; i++) {
        res->regs[i] = regs[i];
    }
}

/*
 * Compute the target of a relative branch: pc + 4 + (int8)imm * 4.
 * Returns 1 and stores the target on success, 0 if the target falls
 * outside the code window [0, len).
 */
static int vm_branch_target(uint32_t pc, unsigned char imm_byte, size_t len,
                            uint32_t *target)
{
    int32_t off = (int32_t)(int8_t)imm_byte;
    int64_t t = (int64_t)pc + 4 + 4 * (int64_t)off;

    if (t < 0 || (uint64_t)t >= (uint64_t)len) {
        return 0;
    }
    *target = (uint32_t)t;
    return 1;
}

int vm_run(const unsigned char *code, size_t len, unsigned char *mem,
           size_t mem_len, unsigned max_steps, vm_result *res)
{
    uint32_t regs[VM_NREGS] = {0, 0, 0, 0, 0, 0, 0, 0};
    uint32_t pc = 0;
    uint32_t steps = 0;
    int rc = VM_OK;

    if (res == NULL) {
        return -VM_EINVAL;
    }

    /* Validated results are still "filled" even on an invalid argument. */
    vm_fill_result(res, VM_EINVAL, 0, 0, regs);

    if (code == NULL || len == 0 || (len % 4) != 0) {
        return -VM_EINVAL;
    }
    if (mem == NULL && mem_len != 0) {
        return -VM_EINVAL;
    }

    for (;;) {
        unsigned char op;
        unsigned rd;
        unsigned rs;
        unsigned imm;
        uint32_t target;

        if (steps >= max_steps) {
            rc = VM_ESTEP;
            break;
        }
        if ((size_t)pc >= len) {
            /* No instruction at pc: execution would leave the code. */
            rc = VM_EFAULT;
            break;
        }

        op = code[pc];
        rd = code[pc + 1];
        rs = code[pc + 2];
        imm = code[pc + 3];

        if (op == VM_OP_HALT) {
            /* halt counts as one step and leaves pc past itself. */
            steps++;
            pc += 4;
            rc = VM_OK;
            break;
        }

        switch (op) {
        case VM_OP_LI:
            if (rd >= VM_NREGS) {
                rc = VM_EBADREG;
                goto done;
            }
            regs[rd] = (uint32_t)imm; /* zero-extended 8-bit immediate */
            pc += 4;
            break;

        case VM_OP_ADD:
        case VM_OP_SUB:
        case VM_OP_AND:
        case VM_OP_OR:
            if (rd >= VM_NREGS || rs >= VM_NREGS) {
                rc = VM_EBADREG;
                goto done;
            }
            if (op == VM_OP_ADD) {
                regs[rd] = regs[rd] + regs[rs];
            } else if (op == VM_OP_SUB) {
                regs[rd] = regs[rd] - regs[rs];
            } else if (op == VM_OP_AND) {
                regs[rd] = regs[rd] & regs[rs];
            } else {
                regs[rd] = regs[rd] | regs[rs];
            }
            pc += 4;
            break;

        case VM_OP_LD:
            if (rd >= VM_NREGS) {
                rc = VM_EBADREG;
                goto done;
            }
            if ((size_t)imm >= mem_len) {
                rc = VM_EFAULT;
                goto done;
            }
            regs[rd] = (uint32_t)mem[imm];
            pc += 4;
            break;

        case VM_OP_ST:
            if (rd >= VM_NREGS) {
                rc = VM_EBADREG;
                goto done;
            }
            if ((size_t)imm >= mem_len) {
                rc = VM_EFAULT;
                goto done;
            }
            mem[imm] = (unsigned char)(regs[rd] & 0xFFu);
            pc += 4;
            break;

        case VM_OP_BEQZ:
            if (rd >= VM_NREGS) {
                rc = VM_EBADREG;
                goto done;
            }
            if (regs[rd] == 0) {
                if (!vm_branch_target(pc, (unsigned char)imm, len, &target)) {
                    rc = VM_EFAULT;
                    goto done;
                }
                pc = target;
            } else {
                pc += 4;
            }
            break;

        case VM_OP_JMP:
            if (!vm_branch_target(pc, (unsigned char)imm, len, &target)) {
                rc = VM_EFAULT;
                goto done;
            }
            pc = target;
            break;

        default:
            rc = VM_EBADOP;
            goto done;
        }

        steps++;
    }

done:
    vm_fill_result(res, rc, pc, steps, regs);
    return rc == VM_OK ? 0 : -rc;
}
