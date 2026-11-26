#include "vm.h"

/*
 * Tiny bytecode VM. All state (registers, pc, step counter) is local to this
 * call; the caller owns the code and memory windows. No allocation, threads,
 * signals, or I/O are used.
 */
int vm_run(const unsigned char *code, size_t len, unsigned char *mem,
           size_t mem_len, unsigned max_steps, vm_result *res)
{
    /* Without a result slot there is nowhere to record the trap. */
    if (res == 0)
        return -VM_EINVAL;

    res->code = VM_OK;
    res->pc = 0;
    res->steps = 0;
    for (int i = 0; i < 8; i++)
        res->regs[i] = 0;

    /* Argument validation (SPEC: len is a positive multiple of 4; mem may be
     * NULL only when mem_len is 0). pc is 32-bit, so len must fit. */
    if (code == 0 || len == 0 || (len & 3u) != 0 || len > UINT32_MAX) {
        res->code = VM_EINVAL;
        return -VM_EINVAL;
    }
    if (mem == 0 && mem_len != 0) {
        res->code = VM_EINVAL;
        return -VM_EINVAL;
    }

    uint32_t regs[8] = {0};
    uint32_t pc = 0;
    uint32_t steps = 0;
    int trap = VM_OK;

    for (;;) {
        /* Step budget: the instruction at pc has not run yet. */
        if (steps >= max_steps) {
            trap = VM_ESTEP;
            goto out;
        }
        /* Fetch bounds: catches falling off the end and bad branch targets. */
        if ((size_t)pc + 4u > len) {
            trap = VM_EFAULT;
            goto out;
        }

        unsigned op  = code[pc];
        unsigned rd  = code[pc + 1];
        unsigned rs  = code[pc + 2];
        unsigned imm = code[pc + 3];

        /* The instruction was fetched and dispatched, so it counts as a step
         * even if it traps during decoding or execution. */
        steps++;

        switch (op) {
        case 1: /* li rd, imm */
            if (rd > 7u) { trap = VM_EBADREG; goto out; }
            regs[rd] = imm;
            pc += 4u;
            break;

        case 2: /* add rd, rs */
        case 3: /* sub rd, rs */
        case 4: /* and rd, rs */
        case 5: /* or  rd, rs */
            if (rd > 7u || rs > 7u) { trap = VM_EBADREG; goto out; }
            switch (op) {
            case 2: regs[rd] = regs[rd] + regs[rs]; break; /* wraps mod 2^32 */
            case 3: regs[rd] = regs[rd] - regs[rs]; break;
            case 4: regs[rd] = regs[rd] & regs[rs]; break;
            default: regs[rd] = regs[rd] | regs[rs]; break;
            }
            pc += 4u;
            break;

        case 6: /* ld rd, [imm] */
            if (rd > 7u) { trap = VM_EBADREG; goto out; }
            if (imm >= mem_len) { trap = VM_EFAULT; goto out; }
            regs[rd] = mem[imm];
            pc += 4u;
            break;

        case 7: /* st rd, [imm] */
            if (rd > 7u) { trap = VM_EBADREG; goto out; }
            if (imm >= mem_len) { trap = VM_EFAULT; goto out; }
            mem[imm] = (unsigned char)(regs[rd] & 0xFFu);
            pc += 4u;
            break;

        case 8: /* beqz rd, imm */
            if (rd > 7u) { trap = VM_EBADREG; goto out; }
            if (regs[rd] == 0u) {
                /* Signed 8-bit instruction offset relative to next insn. */
                int64_t target = (int64_t)pc + 4
                               + (int64_t)(int8_t)imm * 4;
                pc = (uint32_t)target; /* negative wraps; fetch check traps */
            } else {
                pc += 4u;
            }
            break;

        case 9: /* jmp imm */
        {
            int64_t target = (int64_t)pc + 4
                           + (int64_t)(int8_t)imm * 4;
            pc = (uint32_t)target;
            break;
        }

        case 10: /* halt */
            pc += 4u;
            trap = VM_OK;
            goto out;

        default:
            trap = VM_EBADOP;
            goto out;
        }
    }

out:
    res->code = trap;
    res->pc = pc;
    res->steps = steps;
    for (int i = 0; i < 8; i++)
        res->regs[i] = regs[i];
    return trap == VM_OK ? 0 : -trap;
}
