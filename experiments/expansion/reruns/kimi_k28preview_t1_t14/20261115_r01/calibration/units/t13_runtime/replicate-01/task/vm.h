#ifndef VM_H
#define VM_H

#include <stddef.h>
#include <stdint.h>

/*
 * Tiny bytecode virtual machine (deterministic, no I/O).
 *
 * Code is a sequence of 4-byte little-endian instructions [opcode, rd, rs, imm].
 * There are 8 registers (32-bit, initially 0) and a caller-provided memory
 * window used by ld/st. Branches use a signed 8-bit instruction offset relative
 * to the next instruction. Arithmetic wraps modulo 2^32.
 *
 * vm_run() executes until halt, a trap, or the step budget:
 *   return 0 on halt (res->code == VM_OK)
 *   return a negative -VM_E* code on a trap (res is still filled)
 *
 * Trap codes (positive in res->code, negated in the return):
 *   VM_EINVAL  bad argument or code length
 *   VM_EBADOP  unknown opcode
 *   VM_EBADREG register field outside r0..r7
 *   VM_EFAULT  branch target outside the code, or ld/st outside the memory
 *   VM_ESTEP   step budget exhausted
 */

#define VM_OK 0
#define VM_EINVAL 1
#define VM_EBADOP 2
#define VM_EBADREG 3
#define VM_EFAULT 4
#define VM_ESTEP 5

typedef struct {
    int code;            /* VM_OK or a positive VM_E* trap code */
    uint32_t pc;         /* byte offset of the faulting/next instruction */
    uint32_t steps;      /* instructions executed, including halt */
    uint32_t regs[8];    /* register snapshot at halt/trap */
} vm_result;

/*
 * Run `code` (len bytes, a positive multiple of 4) against `mem` (mem_len
 * bytes; may be NULL only when mem_len is 0) with at most `max_steps`
 * instructions. On success returns 0 and fills *res; on a trap returns the
 * negated trap code and still fills *res. res must not be NULL.
 */
int vm_run(const unsigned char *code, size_t len, unsigned char *mem,
           size_t mem_len, unsigned max_steps, vm_result *res);

#endif /* VM_H */
