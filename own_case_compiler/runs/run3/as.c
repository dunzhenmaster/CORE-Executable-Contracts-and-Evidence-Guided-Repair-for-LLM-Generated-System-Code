#include "as.h"

#include <string.h>

/*
 * Tiny two-pass assembler.
 *
 * Pass 1 parses each source line, builds the instruction list and the label
 * table (label -> instruction index), and validates tokens/operands.
 * Pass 2 resolves branch targets, checks offsets, and encodes the output.
 *
 * All bookkeeping lives in fixed-size static tables; no allocation is used.
 */

typedef struct {
    int opcode;
    int rd;
    int rs;
    long imm;          /* immediate value, or resolved branch offset */
    int line;          /* 1-based source line */
    int has_label;     /* nonzero for beqz/jmp */
    char target[16];   /* branch target label name */
} as_insn;

typedef struct {
    char name[16];
    int pc;            /* instruction index the label refers to */
} as_label;

static as_insn g_insns[AS_MAX_INSTRUCTIONS];
static as_label g_labels[AS_MAX_LABELS];
static char g_line[AS_MAX_SOURCE + 2];

static int set_error(int line, int code, size_t *out_len, as_error *err)
{
    if (out_len != NULL) {
        *out_len = 0;
    }
    if (err != NULL) {
        err->line = line;
        err->code = code;
    }
    return -code;
}

/* Trim leading blanks and trailing blanks/CR in place; returns new start. */
static char *trim(char *s)
{
    char *start = s;
    size_t n;

    while (*start == ' ' || *start == '\t') {
        start++;
    }
    n = strlen(start);
    while (n > 0 && (start[n - 1] == ' ' || start[n - 1] == '\t' ||
                     start[n - 1] == '\r')) {
        start[--n] = '\0';
    }
    return start;
}

static int is_name_start(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

static int is_name_char(char c)
{
    return is_name_start(c) || (c >= '0' && c <= '9');
}

/* Label names: [A-Za-z_][A-Za-z0-9_]*, 1..15 characters. */
static int valid_name(const char *s)
{
    size_t i;
    size_t n = strlen(s);

    if (n == 0 || n > 15) {
        return 0;
    }
    if (!is_name_start(s[0])) {
        return 0;
    }
    for (i = 1; i < n; i++) {
        if (!is_name_char(s[i])) {
            return 0;
        }
    }
    return 1;
}

/* Registers are exactly "r0".."r7". */
static int parse_reg(const char *s, int *reg)
{
    if (s[0] != 'r' || s[1] < '0' || s[1] > '7' || s[2] != '\0') {
        return 0;
    }
    *reg = (int)(s[1] - '0');
    return 1;
}

/* Decimal immediate, 0..255. Returns 0 or a positive AS_E* code. */
static int parse_imm(const char *s, long *value)
{
    const char *p = s;
    unsigned long acc = 0;
    int negative = 0;

    if (*p == '+' || *p == '-') {
        negative = (*p == '-');
        p++;
    }
    if (*p == '\0') {
        return AS_EINVAL;
    }
    while (*p != '\0') {
        if (*p < '0' || *p > '9') {
            return AS_EINVAL;
        }
        if (acc <= 1000000UL) {
            acc = acc * 10UL + (unsigned long)(*p - '0');
        }
        p++;
    }
    if (negative || acc > 255UL) {
        return AS_ERANGE;
    }
    *value = (long)acc;
    return 0;
}

static int opcode_of(const char *mnemonic)
{
    static const char *const names[] = {
        "li", "add", "sub", "and", "or", "ld", "st", "beqz", "jmp", "halt"
    };
    int i;

    for (i = 0; i < 10; i++) {
        if (strcmp(mnemonic, names[i]) == 0) {
            return i + 1;
        }
    }
    return -1;
}

static int operand_count(int opcode)
{
    if (opcode == 9) {          /* jmp label */
        return 1;
    }
    if (opcode == 10) {         /* halt */
        return 0;
    }
    return 2;
}

int as_assemble(const char *src, unsigned char *out, size_t cap, size_t *out_len,
                as_error *err)
{
    const char *p;
    int line_no = 0;
    int icount = 0;
    int lcount = 0;
    int i;
    size_t need;
    unsigned char bytes[AS_OUT_BYTES];

    if (out_len != NULL) {
        *out_len = 0;
    }
    if (src == NULL) {
        return set_error(0, AS_EINVAL, out_len, err);
    }
    if (strlen(src) > (size_t)AS_MAX_SOURCE) {
        return set_error(0, AS_EBIG, out_len, err);
    }

    p = src;
    while (*p != '\0') {
        const char *eol = strchr(p, '\n');
        size_t len = (eol != NULL) ? (size_t)(eol - p) : strlen(p);
        char *line;
        char *tok_end;
        char saved;
        char *rest;
        size_t tlen;

        line_no++;
        memcpy(g_line, p, len);
        g_line[len] = '\0';

        {
            char *semi = strchr(g_line, ';');
            if (semi != NULL) {
                *semi = '\0';
            }
        }

        line = trim(g_line);
        if (*line != '\0') {
            tok_end = line;
            while (*tok_end != '\0' && *tok_end != ' ' && *tok_end != '\t') {
                tok_end++;
            }
            saved = *tok_end;
            *tok_end = '\0';
            rest = (saved != '\0') ? trim(tok_end + 1) : tok_end;
            tlen = strlen(line);

            if (tlen > 0 && line[tlen - 1] == ':') {
                int j;

                line[tlen - 1] = '\0';
                if (!valid_name(line) || *rest != '\0') {
                    return set_error(line_no, AS_EINVAL, out_len, err);
                }
                for (j = 0; j < lcount; j++) {
                    if (strcmp(g_labels[j].name, line) == 0) {
                        return set_error(line_no, AS_EDUPLABEL, out_len, err);
                    }
                }
                if (lcount >= AS_MAX_LABELS) {
                    return set_error(line_no, AS_EBIG, out_len, err);
                }
                strcpy(g_labels[lcount].name, line);
                g_labels[lcount].pc = icount;
                lcount++;
            } else {
                char *args[4];
                int nargs = 0;
                int opcode;
                int want;
                as_insn *ins;

                opcode = opcode_of(line);
                if (opcode < 0) {
                    return set_error(line_no, AS_EINVAL, out_len, err);
                }

                if (*rest != '\0') {
                    char *q = rest;
                    for (;;) {
                        char *comma;
                        char *field;

                        if (nargs == 4) {
                            return set_error(line_no, AS_EINVAL, out_len, err);
                        }
                        comma = strchr(q, ',');
                        if (comma != NULL) {
                            *comma = '\0';
                        }
                        field = trim(q);
                        if (*field == '\0') {
                            return set_error(line_no, AS_EINVAL, out_len, err);
                        }
                        args[nargs++] = field;
                        if (comma == NULL) {
                            break;
                        }
                        q = comma + 1;
                    }
                }

                want = operand_count(opcode);
                if (nargs != want) {
                    return set_error(line_no, AS_EINVAL, out_len, err);
                }
                if (icount >= AS_MAX_INSTRUCTIONS) {
                    return set_error(line_no, AS_EBIG, out_len, err);
                }

                ins = &g_insns[icount];
                memset(ins, 0, sizeof *ins);
                ins->line = line_no;
                ins->opcode = opcode;

                if (opcode == 1 || opcode == 6 || opcode == 7) {
                    int rd;
                    long imm;
                    int rc;

                    if (!parse_reg(args[0], &rd)) {
                        return set_error(line_no, AS_EBADREG, out_len, err);
                    }
                    rc = parse_imm(args[1], &imm);
                    if (rc != 0) {
                        return set_error(line_no, rc, out_len, err);
                    }
                    ins->rd = rd;
                    ins->imm = imm;
                } else if (opcode >= 2 && opcode <= 5) {
                    int rd;
                    int rs;

                    if (!parse_reg(args[0], &rd) || !parse_reg(args[1], &rs)) {
                        return set_error(line_no, AS_EBADREG, out_len, err);
                    }
                    ins->rd = rd;
                    ins->rs = rs;
                } else if (opcode == 8) {
                    int rd;

                    if (!parse_reg(args[0], &rd)) {
                        return set_error(line_no, AS_EBADREG, out_len, err);
                    }
                    if (!valid_name(args[1])) {
                        return set_error(line_no, AS_EINVAL, out_len, err);
                    }
                    ins->rd = rd;
                    ins->has_label = 1;
                    strcpy(ins->target, args[1]);
                } else if (opcode == 9) {
                    if (!valid_name(args[0])) {
                        return set_error(line_no, AS_EINVAL, out_len, err);
                    }
                    ins->has_label = 1;
                    strcpy(ins->target, args[0]);
                }
                icount++;
            }
        }

        if (eol == NULL) {
            break;
        }
        p = eol + 1;
    }

    /* Pass 2: resolve branch targets and validate offsets. */
    for (i = 0; i < icount; i++) {
        if (g_insns[i].has_label) {
            int j;
            int pc = -1;
            long offset;

            for (j = 0; j < lcount; j++) {
                if (strcmp(g_labels[j].name, g_insns[i].target) == 0) {
                    pc = g_labels[j].pc;
                    break;
                }
            }
            if (pc < 0) {
                return set_error(g_insns[i].line, AS_EUNDEF, out_len, err);
            }
            offset = (long)pc - (long)(i + 1);
            if (offset < -128L || offset > 127L) {
                return set_error(g_insns[i].line, AS_ERANGE, out_len, err);
            }
            g_insns[i].imm = offset;
        }
    }

    need = (size_t)icount * 4u;
    if (need > cap || (need > 0u && out == NULL)) {
        return set_error(0, AS_ENOSPC, out_len, err);
    }

    for (i = 0; i < icount; i++) {
        bytes[4 * i + 0] = (unsigned char)g_insns[i].opcode;
        bytes[4 * i + 1] = (unsigned char)g_insns[i].rd;
        bytes[4 * i + 2] = (unsigned char)g_insns[i].rs;
        bytes[4 * i + 3] =
            (unsigned char)((unsigned long)g_insns[i].imm & 0xFFUL);
    }
    if (need > 0u) {
        memcpy(out, bytes, need);
    }
    if (out_len != NULL) {
        *out_len = need;
    }
    if (err != NULL) {
        err->line = 0;
        err->code = 0;
    }
    return 0;
}
