#ifndef AS_H
#define AS_H

#include <stddef.h>

/*
 * Tiny two-pass assembler for a stack machine (deterministic, no I/O).
 *
 * Source text is a sequence of lines:
 *   - blank lines and lines whose first non-space character is ';' are ignored,
 *   - a label line is `name:` with no other token,
 *   - an instruction line is `mnemonic operands` (see SPEC.md).
 *
 * Instructions are 4 bytes: [opcode, rd, rs, imm8], little-endian. Branch
 * immediates are signed instruction offsets relative to the next instruction.
 *
 * as_assemble() returns 0 on success and sets *out_len to the byte count; on
 * error it returns the negated AS_E* code and fills err->line (1-based) and
 * err->code. On error *out_len is 0 and the output buffer is not relied upon.
 */

#define AS_MAX_INSTRUCTIONS 64
#define AS_MAX_LABELS       16
#define AS_MAX_SOURCE       1024
#define AS_OUT_BYTES        (AS_MAX_INSTRUCTIONS * 4)

#define AS_EINVAL    1
#define AS_EBADREG   2
#define AS_ERANGE    3
#define AS_EDUPLABEL 4
#define AS_EUNDEF    5
#define AS_ENOSPC    6
#define AS_EBIG      7

typedef struct {
    int line;   /* 1-based line number, 0 when not applicable */
    int code;   /* positive AS_E* code */
} as_error;

/* Assemble `src` into `out` (capacity `cap`). */
int as_assemble(const char *src, unsigned char *out, size_t cap, size_t *out_len,
                as_error *err);

#endif /* AS_H */
