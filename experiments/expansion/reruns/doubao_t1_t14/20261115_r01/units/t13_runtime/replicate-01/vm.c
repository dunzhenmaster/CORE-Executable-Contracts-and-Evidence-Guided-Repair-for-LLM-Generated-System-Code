#include "vm.h"

/*
 * Tiny bytecode VM. All state (registers, pc, step counter) is local to the
 * call; no allocation, threads, signals, or I/O.
 *
 * Instruction layout (4 bytes, little-endian fields are single bytes so
 * endianness of the host is irrelevant): [opcode, rd, rs, imm].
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

int vm_run(const unsigned char *code, size_t len, unsigned char *mem,
           size_t mem_len, unsigned max_steps, vm_result *res) {
    /* res is the only way to report a trap, so a NULL res is unrecoverable. */
    if (res == NULL) {
        return -VM_EINVAL;
    }

    res->code  = VM_OK;
    res->pc    = 0;
    res->steps = 0;
    for (int i = 0; i < 8; i++) {
        res->regs[i] = 0;
    }

    /* Argument validation: code must be a positive multiple of 4 bytes, and
     * mem may be NULL only when there is no memory to address. */
    if (code == NULL || len == 0U || (len % 4U) != 0U ||
        (mem == NULL && mem_len != 0U)) {
        res->code = VM_EINVAL;
        return -VM_EINVAL;
    }

    uint32_t regs[8] = {0};
    size_t   pc    = 0;
    unsigned steps = 0;
    int      err   = VM_OK;

    while (steps < max_steps) {
        /* Fetch: falling through the end of the code is a fault. */
        if (pc + 4U > len) {
            err = VM_EFAULT;
            break;
        }

        const unsigned char op  = code[pc];
        const unsigned char rd  = code[pc + 1U];
        const unsigned char rs  = code[pc + 2U];
        const unsigned char imm = code[pc + 3U];

        switch (op) {
        case OP_LI:
            if (rd >= 8U) {
                err = VM_EBADREG;
                goto trap;
            }
            /* imm is an unsigned byte, so this is a zero extension. */
            regs[rd] = (uint32_t)imm;
            break;

        case OP_ADD:
        case OP_SUB:
        case OP_AND:
        case OP_OR:
            if (rd >= 8U || rs >= 8U) {
                err = VM_EBADREG;
                goto trap;
            }
            /* Unsigned arithmetic wraps modulo 2^32 by C semantics. */
            switch (op) {
            case OP_ADD:
                regs[rd] = regs[rd] + regs[rs];
                break;
            case OP_SUB:
                regs[rd] = regs[rd] - regs[rs];
                break;
            case OP_AND:
                regs[rd] = regs[rd] & regs[rs];
                break;
            default: /* OP_OR */
                regs[rd] = regs[rd] | regs[rs];
                break;
            }
            break;

        case OP_LD:
            if (rd >= 8U) {
                err = VM_EBADREG;
                goto trap;
            }
            if ((size_t)imm >= mem_len) {
                err = VM_EFAULT;
                goto trap;
            }
            /* Byte load, implicitly zero-extended into the 32-bit register. */
            regs[rd] = (uint32_t)mem[imm];
            break;

        case OP_ST:
            if (rd >= 8U) {
                err = VM_EBADREG;
                goto trap;
            }
            if ((size_t)imm >= mem_len) {
                err = VM_EFAULT;
                goto trap;
            }
            mem[imm] = (unsigned char)(regs[rd] & 0xFFu);
            break;

        case OP_BEQZ:
            if (rd >= 8U) {
                err = VM_EBADREG;
                goto trap;
            }
            if (regs[rd] == 0U) {
                const long target =
                    (long)pc + 4L + (long)(int8_t)imm * 4L;
                /* Target must point at a complete instruction in the code. */
                if (target < 0L || (size_t)target + 4U > len) {
                    err = VM_EFAULT;
                    goto trap;
                }
                pc = (size_t)target;
            } else {
                pc += 4U;
            }
            steps++;
            continue;

        case OP_JMP: {
            const long target =
                (long)pc + 4L + (long)(int8_t)imm * 4L;
            if (target < 0L || (size_t)target + 4U > len) {
                err = VM_EFAULT;
                goto trap;
            }
            pc = (size_t)target;
            steps++;
            continue;
        }

        case OP_HALT:
            /* halt counts as one executed step; pc points at the next slot. */
            steps++;
            pc += 4U;
            res->code  = VM_OK;
            res->pc    = (uint32_t)pc;
            res->steps = (uint32_t)steps;
            for (int i = 0; i < 8; i++) {
                res->regs[i] = regs[i];
            }
            return 0;

        default:
            err = VM_EBADOP;
            goto trap;
        }

        pc += 4U;
        steps++;
    }

    /* Loop exited without halt: the step budget is exhausted (unless a
     * fetch-time fault was already recorded). */
    if (err == VM_OK) {
        err = VM_ESTEP;
    }

trap:
    /* Faulting instruction is not counted; pc is its byte offset. */
    res->code  = err;
    res->pc    = (uint32_t)pc;
    res->steps = (uint32_t)steps;
    for (int i = 0; i < 8; i++) {
        res->regs[i] = regs[i];
    }
    return -err;
}
