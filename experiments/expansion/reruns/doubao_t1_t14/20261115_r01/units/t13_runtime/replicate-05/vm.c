#include "vm.h"

/*
 * Tiny bytecode VM. All state (registers, pc, step counter) is local to this
 * call; no allocation, threads, signals, or I/O.
 *
 * Instructions are 4 bytes: [opcode, rd, rs, imm], pc is a byte offset.
 * A step is one fetched/dispatched instruction (halt included). Trap policy:
 *   - argument/shape errors are rejected up front (VM_EINVAL)
 *   - pc bounds are checked at fetch time (VM_EFAULT, pc = bad address)
 *   - unknown opcode -> VM_EBADOP, bad register field -> VM_EBADREG
 *   - ld/st outside the memory window, or branch outside the code -> VM_EFAULT
 *   - step budget exhausted before the next fetch -> VM_ESTEP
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

/* Compute a branch target relative to the next instruction (pc + 4). */
static int64_t branch_target(uint32_t pc, unsigned imm)
{
    return (int64_t)pc + 4 + (int64_t)(int8_t)imm * 4;
}

int vm_run(const unsigned char *code, size_t len, unsigned char *mem,
           size_t mem_len, unsigned max_steps, vm_result *res)
{
    uint32_t regs[8] = {0};
    uint32_t pc = 0;
    uint32_t steps = 0;
    int trap = VM_OK;

    /* res is always filled when available, even for argument errors. */
    if (res != NULL) {
        res->code = VM_OK;
        res->pc = 0;
        res->steps = 0;
        for (int i = 0; i < 8; i++) {
            res->regs[i] = 0;
        }
    }

    if (res == NULL || code == NULL || len == 0U || (len % 4U) != 0U ||
        (mem == NULL && mem_len != 0U)) {
        if (res != NULL) {
            res->code = VM_EINVAL;
        }
        return -VM_EINVAL;
    }

    for (;;) {
        if (steps >= max_steps) {
            trap = VM_ESTEP;
            break;
        }
        /* Fetch: pc must address a complete 4-byte instruction. */
        if ((size_t)pc + 4U > len) {
            trap = VM_EFAULT;
            break;
        }

        unsigned op  = code[pc + 0];
        unsigned rd  = code[pc + 1];
        unsigned rs  = code[pc + 2];
        unsigned imm = code[pc + 3];
        steps++;

        switch (op) {
        case OP_HALT:
            goto finish;

        case OP_LI:
            if (rd >= 8U) {
                trap = VM_EBADREG;
                goto finish;
            }
            regs[rd] = imm;                 /* imm is already zero-extended */
            pc += 4U;
            break;

        case OP_ADD:
        case OP_SUB:
        case OP_AND:
        case OP_OR:
            if (rd >= 8U || rs >= 8U) {
                trap = VM_EBADREG;
                goto finish;
            }
            switch (op) {
            case OP_ADD:
                regs[rd] = regs[rd] + regs[rs];   /* wraps mod 2^32 */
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
            pc += 4U;
            break;

        case OP_LD:
            if (rd >= 8U) {
                trap = VM_EBADREG;
                goto finish;
            }
            if ((size_t)imm >= mem_len) {
                trap = VM_EFAULT;
                goto finish;
            }
            regs[rd] = mem[imm];
            pc += 4U;
            break;

        case OP_ST:
            if (rd >= 8U) {
                trap = VM_EBADREG;
                goto finish;
            }
            if ((size_t)imm >= mem_len) {
                trap = VM_EFAULT;
                goto finish;
            }
            mem[imm] = (unsigned char)(regs[rd] & 0xFFU);
            pc += 4U;
            break;

        case OP_BEQZ: {
            if (rd >= 8U) {
                trap = VM_EBADREG;
                goto finish;
            }
            if (regs[rd] != 0U) {
                pc += 4U;
                break;
            }
            /* fall through to branch handling shared with jmp */
        } /* fallthrough */

        case OP_JMP: {
            int64_t target = branch_target(pc, imm);
            if (target < 0 || (uint64_t)target + 4U > (uint64_t)len) {
                /* Report the unreachable target when it is representable. */
                if (target >= 0) {
                    pc = (uint32_t)target;
                }
                trap = VM_EFAULT;
                goto finish;
            }
            pc = (uint32_t)target;
            break;
        }

        default:
            trap = VM_EBADOP;
            goto finish;
        }
    }

finish:
    res->code = trap;
    res->pc = pc;
    res->steps = steps;
    for (int i = 0; i < 8; i++) {
        res->regs[i] = regs[i];
    }
    return trap == VM_OK ? 0 : -trap;
}
