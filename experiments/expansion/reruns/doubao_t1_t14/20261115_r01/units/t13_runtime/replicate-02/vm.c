#include "vm.h"

/*
 * Tiny bytecode virtual machine. Every piece of state (register file, pc,
 * step counter) is local to the vm_run() call: no allocation, threads,
 * signals, atomics, or host I/O.
 */

/* Snapshot the current state into *res and return the API status value. */
static int finish(vm_result *res, int code, uint32_t pc, uint32_t steps,
                  const uint32_t regs[8]) {
    res->code = (uint32_t)code;
    res->pc = pc;
    res->steps = steps;
    for (int i = 0; i < 8; i++)
        res->regs[i] = regs[i];
    return code == VM_OK ? 0 : -code;
}

int vm_run(const unsigned char *code, size_t len, unsigned char *mem,
           size_t mem_len, unsigned max_steps, vm_result *res) {
    uint32_t regs[8] = {0};
    uint32_t pc = 0;
    uint32_t steps = 0;

    if (res == NULL)
        return -VM_EINVAL;

    /* res is always populated; pre-fill it for the argument-validation path. */
    res->code = VM_EINVAL;
    res->pc = 0;
    res->steps = 0;
    for (int i = 0; i < 8; i++)
        res->regs[i] = 0;

    if (code == NULL || len == 0U || (len % 4U) != 0U ||
        (mem == NULL && mem_len != 0U))
        return -VM_EINVAL;

    for (;;) {
        /* Budget check first: the instruction at pc is not executed. */
        if (steps >= max_steps)
            return finish(res, VM_ESTEP, pc, steps, regs);

        /* No full instruction left to fetch: pc has left the code window. */
        if (pc >= len)
            return finish(res, VM_EFAULT, pc, steps, regs);

        unsigned int op  = code[pc];
        unsigned int rd  = code[pc + 1U];
        unsigned int rs  = code[pc + 2U];
        unsigned int imm = code[pc + 3U];
        steps++; /* every fetched instruction counts, halt and traps included */

        switch (op) {
        case 1U: /* li rd, imm */
            if (rd >= 8U)
                return finish(res, VM_EBADREG, pc, steps, regs);
            regs[rd] = imm; /* imm is a byte: zero extension is automatic */
            pc += 4U;
            break;

        case 2U: /* add rd, rs */
        case 3U: /* sub rd, rs */
        case 4U: /* and rd, rs */
        case 5U: /* or  rd, rs */
            if (rd >= 8U || rs >= 8U)
                return finish(res, VM_EBADREG, pc, steps, regs);
            /* Unsigned 32-bit arithmetic wraps modulo 2^32 by definition. */
            if (op == 2U)
                regs[rd] = regs[rd] + regs[rs];
            else if (op == 3U)
                regs[rd] = regs[rd] - regs[rs];
            else if (op == 4U)
                regs[rd] = regs[rd] & regs[rs];
            else
                regs[rd] = regs[rd] | regs[rs];
            pc += 4U;
            break;

        case 6U: /* ld rd, [imm] */
            if (rd >= 8U)
                return finish(res, VM_EBADREG, pc, steps, regs);
            if ((size_t)imm >= mem_len)
                return finish(res, VM_EFAULT, pc, steps, regs);
            regs[rd] = mem[imm];
            pc += 4U;
            break;

        case 7U: /* st rd, [imm] */
            if (rd >= 8U)
                return finish(res, VM_EBADREG, pc, steps, regs);
            if ((size_t)imm >= mem_len)
                return finish(res, VM_EFAULT, pc, steps, regs);
            mem[imm] = (unsigned char)(regs[rd] & 0xFFU);
            pc += 4U;
            break;

        case 8U: { /* beqz rd, imm */
            if (rd >= 8U)
                return finish(res, VM_EBADREG, pc, steps, regs);
            if (regs[rd] != 0U) {
                pc += 4U; /* not taken: behave like a normal instruction */
                break;
            }
            int64_t target =
                (int64_t)pc + 4 + (int)(int8_t)imm * 4;
            if (target < 0 || (uint64_t)target >= len)
                return finish(res, VM_EFAULT, pc, steps, regs);
            pc = (uint32_t)target;
            break;
        }

        case 9U: { /* jmp imm */
            int64_t target =
                (int64_t)pc + 4 + (int)(int8_t)imm * 4;
            if (target < 0 || (uint64_t)target >= len)
                return finish(res, VM_EFAULT, pc, steps, regs);
            pc = (uint32_t)target;
            break;
        }

        case 10U: /* halt */
            return finish(res, VM_OK, pc, steps, regs);

        default:
            return finish(res, VM_EBADOP, pc, steps, regs);
        }
    }
}
