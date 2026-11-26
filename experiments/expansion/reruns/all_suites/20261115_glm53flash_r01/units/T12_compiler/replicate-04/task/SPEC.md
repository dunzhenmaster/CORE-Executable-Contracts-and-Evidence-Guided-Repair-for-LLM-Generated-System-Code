# Task: implement a tiny two-pass assembler

Implement the public API declared in `as.h`. Submit exactly one file: `as.c`.

## Language

Lines are separated by `\n` (a trailing `\r` is ignored). Leading/trailing
spaces and tabs are ignored. A `;` starts a comment that runs to end of line.
A blank line is ignored.

A label is a line `name:` (name: `[A-Za-z_][A-Za-z0-9_]*`, at most 15 chars).
A label line contains nothing else. Labels are case-sensitive and unique.

An instruction line is a lowercase mnemonic followed by comma-separated operands:

| mnemonic | operands | encoding (opcode) |
|---|---|---|
| `li`    | `rd, imm`        | 1, rd, 0, imm8 |
| `add`   | `rd, rs`         | 2, rd, rs, 0 |
| `sub`   | `rd, rs`         | 3, rd, rs, 0 |
| `and`   | `rd, rs`         | 4, rd, rs, 0 |
| `or`    | `rd, rs`         | 5, rd, rs, 0 |
| `ld`    | `rd, imm`        | 6, rd, 0, imm8 (address 0..255) |
| `st`    | `rd, imm`        | 7, rd, 0, imm8 |
| `beqz`  | `rd, label`      | 8, rd, 0, offset |
| `jmp`   | `label`          | 9, 0, 0, offset |
| `halt`  | (none)           | 10, 0, 0, 0 |

Registers are `r0`..`r7`. Immediate values are decimal `0..255`. A branch offset
is `target_pc - (pc + 1)` in instructions, encoded as a signed 8-bit byte.
Instructions are 4 bytes little-endian: `[opcode, rd, rs, imm]`.

## Output

`as_assemble` writes `4 * instruction_count` bytes to `out`; `cap` must be large
enough. On success returns 0 and sets `*out_len`; on error returns a negative
`AS_E*` code (see `as.h`) and sets `err->line`/`err->code`.

## What `test_visible.c` checks

One small program: a label, `li`, `add`, `jmp`, `halt`; exact bytes and length.
The visible suite is intentionally weak; the hidden suite uses forward/backward
branches, labels at the end, duplicates, undefined labels, register/immediate
edges, comments and capacity failures.

## Submission

- One file: `as.c`.
- Include `"as.h"`.
- Compile: `gcc -std=c11 -Wall -Wextra -I task task/test_visible.c as.c -o visible`
  and run `./visible`; it must print `VISIBLE TESTS PASSED`.
- Do not modify `as.h` or `test_visible.c`.

## Non-goals

- No macros, directives, sections, relocations, linking, optimization, or I/O.
