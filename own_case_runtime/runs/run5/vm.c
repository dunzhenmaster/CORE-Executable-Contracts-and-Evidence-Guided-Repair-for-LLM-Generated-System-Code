#include "vm.h"

/*
 * Tiny bytecode VM.
 *
 * State (registers, pc, step counter) lives entirely on this call's stack;
 * there is no allocation, no I/O, and no global state.
 *
 * Instructions are 4-byte little-endian records [opcode, rd, rs, imm].
 * Trap precedence within one instruction: bad opcode, then bad register
 * fields used by that opcode, then out-of-range memory/branch operands.
 * The faulting instruction is counted in res->steps.
 */
int vm_run(const unsigned char *code, size_t len, unsigned char *mem,
           size_t mem_len, unsigned max_steps, vm_result *res)
{
    uint32_t regs[8];
    uint32_t pc = 0u;
    uint32_t steps = 0u;
    unsigned i;

    if (res == NULL)
        return -VM_EINVAL;

    /* Keep *res well-defined even when a later argument check fails. */
    res->code = VM_OK;
    res->pc = 0u;
    res->steps = 0u;
    for (i = 0u; i < 8u; ++i)
        res->regs[i] = 0u;

    /* code must describe at least one whole 4-byte instruction. */
    if (code == NULL || len == 0u || (len % 4u) != 0u ||
        (uintmax_t)len > (uintmax_t)UINT32_MAX) {
        res->code = VM_EINVAL;
        return -VM_EINVAL;
    }
    /* A NULL memory window is only acceptable when it is empty. */
    if (mem == NULL && mem_len != 0u) {
        res->code = VM_EINVAL;
        return -VM_EINVAL;
    }

    for (i = 0u; i < 8u; ++i)
        regs[i] = 0u;

    for (;;) {
        uint32_t cur;
        unsigned op, rd, rs, imm;
        int32_t off;
        int64_t target;

        if (steps >= max_steps) {          /* budget exhausted */
            res->code = VM_ESTEP;
            res->pc = pc;
            res->steps = steps;
            break;
        }
        if ((uintmax_t)pc + 4u > (uintmax_t)len) { /* ran off the code */
            res->code = VM_EFAULT;
            res->pc = pc;
            res->steps = steps;
            break;
        }

        cur = pc;
        op = (unsigned)code[cur];
        rd = (unsigned)code[cur + 1u];
        rs = (unsigned)code[cur + 2u];
        imm = (unsigned)code[cur + 3u];
        ++steps;

        switch (op) {
        case 1u: /* li rd, imm : rd = zero-extended imm */
            if (rd >= 8u) {
                res->code = VM_EBADREG;
                res->pc = cur;
                res->steps = steps;
                goto finish;
            }
            regs[rd] = (uint32_t)imm;
            pc = cur + 4u;
            break;

        case 2u: /* add rd, rs */
            if (rd >= 8u || rs >= 8u) {
                res->code = VM_EBADREG;
                res->pc = cur;
                res->steps = steps;
                goto finish;
            }
            regs[rd] = regs[rd] + regs[rs];
            pc = cur + 4u;
            break;

        case 3u: /* sub rd, rs */
            if (rd >= 8u || rs >= 8u) {
                res->code = VM_EBADREG;
                res->pc = cur;
                res->steps = steps;
                goto finish;
            }
            regs[rd] = regs[rd] - regs[rs];
            pc = cur + 4u;
            break;

        case 4u: /* and rd, rs */
            if (rd >= 8u || rs >= 8u) {
                res->code = VM_EBADREG;
                res->pc = cur;
                res->steps = steps;
                goto finish;
            }
            regs[rd] = regs[rd] & regs[rs];
            pc = cur + 4u;
            break;

        case 5u: /* or rd, rs */
            if (rd >= 8u || rs >= 8u) {
                res->code = VM_EBADREG;
                res->pc = cur;
                res->steps = steps;
                goto finish;
            }
            regs[rd] = regs[rd] | regs[rs];
            pc = cur + 4u;
            break;

        case 6u: /* ld rd, [imm] */
            if (rd >= 8u) {
                res->code = VM_EBADREG;
                res->pc = cur;
                res->steps = steps;
                goto finish;
            }
            if ((uintmax_t)imm >= (uintmax_t)mem_len) {
                res->code = VM_EFAULT;
                res->pc = cur;
                res->steps = steps;
                goto finish;
            }
            regs[rd] = (uint32_t)mem[imm];
            pc = cur + 4u;
            break;

        case 7u: /* st rd, [imm] : store low byte of rd */
            if (rd >= 8u) {
                res->code = VM_EBADREG;
                res->pc = cur;
                res->steps = steps;
                goto finish;
            }
            if ((uintmax_t)imm >= (uintmax_t)mem_len) {
                res->code = VM_EFAULT;
                res->pc = cur;
                res->steps = steps;
                goto finish;
            }
            mem[imm] = (unsigned char)(regs[rd] & 0xFFu);
            pc = cur + 4u;
            break;

        case 8u: /* beqz rd, imm */
            if (rd >= 8u) {
                res->code = VM_EBADREG;
                res->pc = cur;
                res->steps = steps;
                goto finish;
            }
            if (regs[rd] == 0u) {
                off = (imm < 128u) ? (int32_t)imm : (int32_t)imm - 256;
                target = (int64_t)cur + 4 + (int64_t)off * 4;
                if (target < 0 || target >= (int64_t)len) {
                    res->code = VM_EFAULT;
                    res->pc = cur;
                    res->steps = steps;
                    goto finish;
                }
                pc = (uint32_t)target;
            } else {
                pc = cur + 4u;
            }
            break;

        case 9u: /* jmp imm */
            off = (imm < 128u) ? (int32_t)imm : (int32_t)imm - 256;
            target = (int64_t)cur + 4 + (int64_t)off * 4;
            if (target < 0 || target >= (int64_t)len) {
                res->code = VM_EFAULT;
                res->pc = cur;
                res->steps = steps;
                goto finish;
            }
            pc = (uint32_t)target;
            break;

        case 10u: /* halt : stop successfully, counted as a step */
            res->code = VM_OK;
            res->pc = cur + 4u; /* pc after the halting instruction */
            res->steps = steps;
            goto finish;

        default: /* unknown opcode */
            res->code = VM_EBADOP;
            res->pc = cur;
            res->steps = steps;
            goto finish;
        }
    }

finish:
    for (i = 0u; i < 8u; ++i)
        res->regs[i] = regs[i];
    return (res->code == VM_OK) ? 0 : -res->code;
}
