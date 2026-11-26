# Task: implement a tiny bytecode virtual machine

Implement the public API declared in `vm.h`. Submit exactly one file: `vm.c`.

## Instruction set

Code is 4-byte little-endian instructions `[opcode, rd, rs, imm]`:

| opcode | instruction | semantics |
|---|---|---|
| 1 | `li rd, imm` | rd = zero-extended imm |
| 2 | `add rd, rs` | rd = rd + rs (mod 2^32) |
| 3 | `sub rd, rs` | rd = rd - rs |
| 4 | `and rd, rs` | rd = rd & rs |
| 5 | `or rd, rs`  | rd = rd \| rs |
| 6 | `ld rd, [imm]` | rd = mem[imm] |
| 7 | `st rd, [imm]` | mem[imm] = rd & 0xFF |
| 8 | `beqz rd, imm` | if rd == 0, pc += 4 + (int8)imm * 4 |
| 9 | `jmp imm` | pc += 4 + (int8)imm * 4 |
| 10 | `halt` | stop successfully |

Registers are `r0`..`r7` (the rd/rs bytes); registers start at 0. `pc` is a byte
offset. A normal instruction advances pc by 4. `halt` also counts as one step.

`vm_run` returns 0 on halt, or a negative `-VM_E*` trap code; `res->code` holds
the positive code, `res->pc`/`res->steps`/`res->regs` are always filled.

Do not call the system allocator, create threads, use signals/atomics/barriers,
or write the host file system. All state is local to the call.

## What `test_visible.c` checks

One short program: `li`, `add`, `st`, `halt`; one register pair, one memory byte,
step count and result metadata. The hidden suite uses different arithmetic,
branch targets, trap conditions and step budgets.

## Submission

- One file: `vm.c`.
- Include `"vm.h"`.
- Compile: `gcc -std=c11 -Wall -Wextra -I task task/test_visible.c vm.c -o visible`
  and run `./visible`; it must print `VISIBLE TESTS PASSED`.
- Do not modify `vm.h` or `test_visible.c`.

## Non-goals

- No assembler, no I/O, no interrupts, no timers, no dynamic memory.
