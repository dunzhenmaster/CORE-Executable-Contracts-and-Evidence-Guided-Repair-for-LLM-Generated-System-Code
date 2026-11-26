/*
 * as.c - tiny two-pass assembler.
 *
 * Implements the public API declared in as.h.  No heap allocation, no I/O,
 * no threads, no atomics: all bookkeeping lives in fixed-size arrays owned by
 * the assembly run.
 */

#include "as.h"

#include <string.h>

#define AS_MAX_NAME 16 /* 15 characters + NUL terminator */

/* Opcodes, used directly as the encoded opcode byte. */
enum {
    OP_LI = 1,
    OP_ADD = 2,
    OP_SUB = 3,
    OP_AND = 4,
    OP_OR = 5,
    OP_LD = 6,
    OP_ST = 7,
    OP_BEQZ = 8,
    OP_JMP = 9,
    OP_HALT = 10
};

typedef struct {
    char name[AS_MAX_NAME];
    int pc; /* instruction index the label refers to */
} label_entry;

typedef struct {
    int line;
    int op;
    int rd;
    int rs;
    int imm; /* resolved immediate, or resolved branch offset */
    int has_ref;
    char ref[AS_MAX_NAME];
} insn_entry;

typedef struct {
    as_error *err;
    label_entry labels[AS_MAX_LABELS];
    int label_count;
    insn_entry insns[AS_MAX_INSTRUCTIONS];
    int insn_count;
} asm_state;

typedef struct {
    const char *name;
    int op;
    int nops;
} mnemonic_info;

static const mnemonic_info k_mnemonics[] = {
    { "li", OP_LI, 2 },
    { "add", OP_ADD, 2 },
    { "sub", OP_SUB, 2 },
    { "and", OP_AND, 2 },
    { "or", OP_OR, 2 },
    { "ld", OP_LD, 2 },
    { "st", OP_ST, 2 },
    { "beqz", OP_BEQZ, 2 },
    { "jmp", OP_JMP, 1 },
    { "halt", OP_HALT, 0 }
};

/* Record an error and return the negated code. */
static int fail(asm_state *st, int code, int line)
{
    if (st->err) {
        st->err->line = line;
        st->err->code = code;
    }
    return -code;
}

static int ch_blank(char c)
{
    return c == ' ' || c == '\t';
}

static int ch_alpha(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

static int ch_alnum(char c)
{
    return ch_alpha(c) || (c >= '0' && c <= '9');
}

static char *skip_blanks(char *s)
{
    while (ch_blank(*s)) s++;
    return s;
}

static void trim_tail(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && ch_blank(s[n - 1])) s[--n] = '\0';
}

static int name_ok(const char *s)
{
    size_t n = strlen(s);
    size_t i;

    if (n == 0 || n > 15) return 0;
    if (!ch_alpha(s[0])) return 0;
    for (i = 1; i < n; i++) {
        if (!ch_alnum(s[i])) return 0;
    }
    return 1;
}

/* Parse a register token: exactly "r0" .. "r7". */
static int parse_reg(const char *t, int *reg)
{
    if (t[0] != 'r' || t[1] < '0' || t[1] > '7' || t[2] != '\0') {
        return AS_EBADREG;
    }
    *reg = t[1] - '0';
    return 0;
}

/* Parse a decimal immediate in 0..255. */
static int parse_imm(const char *t, int *val)
{
    const char *p = t;
    int neg = 0;
    int v = 0;

    if (*p == '+' || *p == '-') {
        neg = (*p == '-');
        p++;
    }
    if (*p == '\0') return AS_EINVAL;
    while (*p != '\0') {
        if (*p < '0' || *p > '9') return AS_EINVAL;
        v = v * 10 + (*p - '0');
        if (v > 255) return AS_ERANGE;
        p++;
    }
    if (neg && v != 0) return AS_ERANGE;
    *val = v;
    return 0;
}

/*
 * Split the operand portion into at most 3 tokens (2 are ever valid, the
 * third only exists so an excess count can be diagnosed).  Tokens are trimmed
 * in place.  Returns 0 on success, AS_E* on malformed/empty operand.
 */
static int split_operands(char *rest, char *tok[3], int *count)
{
    int n = 0;
    char *p = rest;

    if (*p == '\0') {
        *count = 0;
        return 0;
    }
    for (;;) {
        char *comma;
        char *t;

        if (n >= 3) return AS_EINVAL;
        comma = strchr(p, ',');
        if (comma) *comma = '\0';
        t = skip_blanks(p);
        trim_tail(t);
        if (*t == '\0') return AS_EINVAL;
        tok[n++] = t;
        if (!comma) break;
        p = comma + 1;
    }
    *count = n;
    return 0;
}

/* Parse one physical source line (already free of ';' comments is done here). */
static int parse_line(asm_state *st, char *line, int lineno)
{
    size_t len = strlen(line);
    char *semi;
    char *s;
    char *colon;
    int rc;

    /* Ignore a trailing '\r' (CRLF input). */
    if (len > 0 && line[len - 1] == '\r') line[len - 1] = '\0';

    /* Strip comment, then surrounding blanks. */
    semi = strchr(line, ';');
    if (semi) *semi = '\0';
    s = skip_blanks(line);
    trim_tail(s);
    if (*s == '\0') return 0;

    colon = strchr(s, ':');
    if (colon) {
        char *after = colon + 1;
        *colon = '\0';
        while (ch_blank(*after)) after++;
        if (*after != '\0') return fail(st, AS_EINVAL, lineno);
        if (!name_ok(s)) return fail(st, AS_EINVAL, lineno);
        {
            int i;
            for (i = 0; i < st->label_count; i++) {
                if (strcmp(st->labels[i].name, s) == 0) {
                    return fail(st, AS_EDUPLABEL, lineno);
                }
            }
        }
        if (st->label_count >= AS_MAX_LABELS) return fail(st, AS_EBIG, lineno);
        strcpy(st->labels[st->label_count].name, s);
        st->labels[st->label_count].pc = st->insn_count;
        st->label_count++;
        return 0;
    }

    /* Instruction line. */
    {
        char *p = s;
        char *rest;
        const mnemonic_info *mi = NULL;
        char *tok[3];
        int ntok = 0;
        int rd = 0;
        int rs = 0;
        int imm = 0;
        int has_ref = 0;
        char ref[AS_MAX_NAME] = { 0 };
        int op;
        size_t i;

        while (*p != '\0' && !ch_blank(*p)) p++;
        if (*p != '\0') {
            *p = '\0';
            rest = p + 1;
        } else {
            rest = p;
        }

        for (i = 0; i < sizeof k_mnemonics / sizeof k_mnemonics[0]; i++) {
            if (strcmp(s, k_mnemonics[i].name) == 0) {
                mi = &k_mnemonics[i];
                break;
            }
        }
        if (!mi) return fail(st, AS_EINVAL, lineno);

        rc = split_operands(rest, tok, &ntok);
        if (rc) return fail(st, rc, lineno);
        if (ntok != mi->nops) return fail(st, AS_EINVAL, lineno);

        op = mi->op;
        switch (op) {
        case OP_LI:
            rc = parse_reg(tok[0], &rd);
            if (rc) return fail(st, rc, lineno);
            rc = parse_imm(tok[1], &imm);
            if (rc) return fail(st, rc, lineno);
            break;
        case OP_ADD:
        case OP_SUB:
        case OP_AND:
        case OP_OR:
            rc = parse_reg(tok[0], &rd);
            if (rc) return fail(st, rc, lineno);
            rc = parse_reg(tok[1], &rs);
            if (rc) return fail(st, rc, lineno);
            break;
        case OP_LD:
        case OP_ST:
            rc = parse_reg(tok[0], &rd);
            if (rc) return fail(st, rc, lineno);
            rc = parse_imm(tok[1], &imm);
            if (rc) return fail(st, rc, lineno);
            break;
        case OP_BEQZ:
            rc = parse_reg(tok[0], &rd);
            if (rc) return fail(st, rc, lineno);
            if (!name_ok(tok[1])) return fail(st, AS_EINVAL, lineno);
            memcpy(ref, tok[1], strlen(tok[1]) + 1);
            has_ref = 1;
            break;
        case OP_JMP:
            if (!name_ok(tok[0])) return fail(st, AS_EINVAL, lineno);
            memcpy(ref, tok[0], strlen(tok[0]) + 1);
            has_ref = 1;
            break;
        case OP_HALT:
            break;
        default:
            return fail(st, AS_EINVAL, lineno);
        }

        if (st->insn_count >= AS_MAX_INSTRUCTIONS) return fail(st, AS_EBIG, lineno);
        {
            insn_entry *in = &st->insns[st->insn_count++];
            in->line = lineno;
            in->op = op;
            in->rd = rd;
            in->rs = rs;
            in->imm = imm;
            in->has_ref = has_ref;
            if (has_ref) memcpy(in->ref, ref, AS_MAX_NAME);
        }
    }
    return 0;
}

int as_assemble(const char *src, unsigned char *out, size_t cap, size_t *out_len,
                as_error *err)
{
    asm_state st;
    char line[AS_MAX_SOURCE + 1];
    const char *p;
    int lineno = 1;
    size_t slen;
    size_t nbytes;
    int i;
    int rc;

    memset(&st, 0, sizeof st);
    st.err = err;

    if (out_len) *out_len = 0;
    if (err) {
        err->line = 0;
        err->code = 0;
    }
    if (src == NULL || out_len == NULL) return fail(&st, AS_EINVAL, 0);

    slen = strlen(src);
    if (slen > AS_MAX_SOURCE) return fail(&st, AS_EBIG, 0);

    /* Pass 1: syntax, labels, instruction collection. */
    p = src;
    for (;;) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);

        memcpy(line, p, llen);
        line[llen] = '\0';

        rc = parse_line(&st, line, lineno);
        if (rc) return rc;

        if (!nl) break;
        p = nl + 1;
        lineno++;
    }

    nbytes = (size_t)st.insn_count * 4u;

    if (cap < nbytes) return fail(&st, AS_ENOSPC, 0);
    if (nbytes > 0 && out == NULL) return fail(&st, AS_EINVAL, 0);

    /* Pass 2: resolve label references to relative offsets. */
    for (i = 0; i < st.insn_count; i++) {
        insn_entry *in = &st.insns[i];
        int target = -1;
        int j;

        if (!in->has_ref) continue;
        for (j = 0; j < st.label_count; j++) {
            if (strcmp(st.labels[j].name, in->ref) == 0) {
                target = st.labels[j].pc;
                break;
            }
        }
        if (target < 0) return fail(&st, AS_EUNDEF, in->line);
        {
            int off = target - (i + 1);
            if (off < -128 || off > 127) return fail(&st, AS_ERANGE, in->line);
            in->imm = off;
        }
    }

    /* Emit: [opcode, rd, rs, imm] per instruction, little-endian bytes. */
    for (i = 0; i < st.insn_count; i++) {
        const insn_entry *in = &st.insns[i];
        unsigned char *b = out + (size_t)i * 4u;

        b[0] = (unsigned char)in->op;
        b[1] = (unsigned char)in->rd;
        b[2] = (unsigned char)in->rs;
        b[3] = (unsigned char)in->imm; /* modulo 256: two's complement byte */
    }

    *out_len = nbytes;
    return 0;
}
