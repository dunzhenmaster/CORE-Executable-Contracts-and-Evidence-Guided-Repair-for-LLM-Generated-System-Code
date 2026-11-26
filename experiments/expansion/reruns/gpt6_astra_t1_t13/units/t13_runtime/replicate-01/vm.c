#include "vm.h"

static int vm_finish(vm_result *out, vm_result *state, int error, size_t pc)
{
    state->code = error;
    state->pc = (uint32_t)pc;
    *out = *state;
    return -error;
}

int vm_run(const unsigned char *code, size_t len, unsigned char *mem,
           size_t mem_len, unsigned max_steps, vm_result *res)
{
    vm_result state = {0};
    size_t pc = 0;

    if (res == NULL)
        return -VM_EINVAL;
    if (code == NULL || len == 0 || len % 4 != 0 ||
        (mem == NULL && mem_len != 0))
        return vm_finish(res, &state, VM_EINVAL, pc);

    for (;;) {
        unsigned op, rd, rs, imm;
        size_t next;

        if (state.steps >= max_steps)
            return vm_finish(res, &state, VM_ESTEP, pc);
        if (pc >= len || len - pc < 4)
            return vm_finish(res, &state, VM_EFAULT, pc);

        op = code[pc];
        rd = code[pc + 1];
        rs = code[pc + 2];
        imm = code[pc + 3];
        if (op < 1 || op > 10)
            return vm_finish(res, &state, VM_EBADOP, pc);
        if (rd >= 8 || rs >= 8)
            return vm_finish(res, &state, VM_EBADREG, pc);

        next = pc + 4;
        switch (op) {
        case 1:
            state.regs[rd] = (uint32_t)imm;
            break;
        case 2:
            state.regs[rd] += state.regs[rs];
            break;
        case 3:
            state.regs[rd] -= state.regs[rs];
            break;
        case 4:
            state.regs[rd] &= state.regs[rs];
            break;
        case 5:
            state.regs[rd] |= state.regs[rs];
            break;
        case 6:
            if ((size_t)imm >= mem_len)
                return vm_finish(res, &state, VM_EFAULT, pc);
            state.regs[rd] = mem[imm];
            break;
        case 7:
            if ((size_t)imm >= mem_len)
                return vm_finish(res, &state, VM_EFAULT, pc);
            mem[imm] = (unsigned char)(state.regs[rd] & 0xffu);
            break;
        case 8:
        case 9:
            if (op == 9 || state.regs[rd] == 0) {
                int offset = imm < 128 ? (int)imm : (int)imm - 256;
                if (offset < 0) {
                    size_t distance = (size_t)(-offset) * 4;
                    if (distance > next)
                        return vm_finish(res, &state, VM_EFAULT, pc);
                    next -= distance;
                } else {
                    size_t distance = (size_t)offset * 4;
                    if (next >= len || distance >= len - next)
                        return vm_finish(res, &state, VM_EFAULT, pc);
                    next += distance;
                }
                if (next >= len)
                    return vm_finish(res, &state, VM_EFAULT, pc);
            }
            break;
        case 10:
            ++state.steps;
            return vm_finish(res, &state, VM_OK, pc);
        }

        ++state.steps;
        pc = next;
    }
}
