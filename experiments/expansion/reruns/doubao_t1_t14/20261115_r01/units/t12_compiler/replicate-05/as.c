#include "as.h"
#include <string.h>

/*
 * Tiny two-pass assembler (no malloc, no I/O).
 *
 * State layout: every working buffer is a fixed-size local array. A label
 * table of AS_MAX_LABELS entries holds each 1..15-char name and its target
 * instruction index; an instruction table of AS_MAX_INSTRUCTIONS entries
 * holds the four output bytes [opcode, rd, rs, imm8] plus, per slot, the
 * source line and (for beqz/jmp) the referenced label name.
 *
 * Pass 1 walks the source once: blank/comment lines are skipped, label lines
 * populate the label table (duplicates rejected), instruction lines are
 * fully validated (mnemonic, operand count, register 0..7, immediate
 * 0..255, label-name syntax) and recorded as slots.
 * Pass 2 resolves each branch label to a pc, computes the signed 8-bit
 * offset target-(pc+1), range-checks it, then emits 4 little-endian bytes
 * per slot. Forward and backward branches are handled identically.
 *
 * Trade-off: the source is scanned once and branches need a second pass,
 * which costs O(instructions) but keeps forward references trivial; all
 * limits are enforced up front with the matching AS_E* code.
 */

#define NAME_MAX 15

#define SH_NONE 0   /* halt: no operands      */
#define SH_REG  1   /* add/sub/and/or: rd, rs */
#define SH_IMM  2   /* li/ld/st: rd, imm      */
#define SH_BR   3   /* beqz: rd, label        */
#define SH_JMP  4   /* jmp: label             */

typedef struct {
    char name[NAME_MAX + 1];
    int  pc;                 /* instruction index the label points at */
} label_t;

typedef struct {
    unsigned char op;
    unsigned char rd;
    unsigned char rs;
    unsigned char imm;
} insn_t;

static int is_space(char c)
{
    return c == ' ' || c == '\t';
}

static int is_alpha(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

static int is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static int is_alnum(char c)
{
    return is_alpha(c) || is_digit(c);
}

static const char *skip_blanks(const char *p)
{
    while (is_space(*p))
        p++;
    return p;
}

static int eq(const char *s, const char *t)
{
    return strcmp(s, t) == 0;
}

static void copy_name(char *dst, const char *src, int n)
{
    int i;

    for (i = 0; i < n; i++)
        dst[i] = src[i];
    dst[n] = '\0';
}

/*
 * Split one source line into buf (comment removed at ';', trailing spaces,
 * tabs and a possible '\r' trimmed). *next points at the following line.
 */
static void get_line(const char *src, const char **next, char *buf, int *plen)
{
    const char *end = src;
    int len = 0;

    while (*end != '\0' && *end != '\n')
        end++;
    while (src < end) {
        if (*src == ';')
            break;
        buf[len++] = *src++;
    }
    while (len > 0 && (is_space(buf[len - 1]) || buf[len - 1] == '\r'))
        len--;
    buf[len] = '\0';
    *plen = len;
    *next = (*end == '\n') ? end + 1 : end;
}

/* Return opcode 1..10 for a mnemonic, or 0 if unknown. */
static int opcode_of(const char *m)
{
    if (eq(m, "li"))   return 1;
    if (eq(m, "add"))  return 2;
    if (eq(m, "sub"))  return 3;
    if (eq(m, "and"))  return 4;
    if (eq(m, "or"))   return 5;
    if (eq(m, "ld"))   return 6;
    if (eq(m, "st"))   return 7;
    if (eq(m, "beqz")) return 8;
    if (eq(m, "jmp"))  return 9;
    if (eq(m, "halt")) return 10;
    return 0;
}

static int shape_of(int op)
{
    switch (op) {
    case 2: case 3: case 4: case 5:
        return SH_REG;
    case 1: case 6: case 7:
        return SH_IMM;
    case 8:
        return SH_BR;
    case 9:
        return SH_JMP;
    default:
        return SH_NONE;              /* halt */
    }
}

/* Parse r0..r7; return register number or -1. */
static int parse_reg(const char *s)
{
    if (s[0] != 'r' || s[1] == '\0' || s[2] != '\0')
        return -1;
    if (s[1] < '0' || s[1] > '7')
        return -1;
    return s[1] - '0';
}

/* Parse a decimal immediate 0..255; return value or -1. */
static int parse_imm(const char *s)
{
    int v = 0;

    if (*s == '\0')
        return -1;
    while (*s) {
        if (!is_digit(*s))
            return -1;
        v = v * 10 + (*s - '0');
        if (v > 255)
            return -1;
        s++;
    }
    return v;
}

/* Validate [A-Za-z_][A-Za-z0-9_]{0,14}. */
static int valid_name(const char *s)
{
    int n = 0;

    if (!is_alpha(*s))
        return 0;
    while (*s) {
        if (!is_alnum(*s))
            return 0;
        if (++n > NAME_MAX)
            return 0;
        s++;
    }
    return 1;
}

static int find_label(const label_t *labels, int n, const char *name)
{
    int i;

    for (i = 0; i < n; i++)
        if (eq(labels[i].name, name))
            return i;
    return -1;
}

/* Split comma-separated operands; blanks around tokens are trimmed. */
static void split_operands(char *rest, char *tok[], int *ntok)
{
    int n = 0;

    *ntok = 0;
    rest = (char *)skip_blanks(rest);
    while (*rest != '\0' && n < 3) {
        char *start = rest;
        int len;

        while (*rest != '\0' && *rest != ',')
            rest++;
        len = (int)(rest - start);
        while (len > 0 && is_space(start[len - 1]))
            start[--len] = '\0';
        tok[n++] = start;
        if (*rest == ',') {
            *rest = '\0';
            rest = (char *)skip_blanks(rest + 1);
            if (*rest == '\0')
                break;              /* dangling comma: short operand list */
        }
    }
    *ntok = n;
}

int as_assemble(const char *src, unsigned char *out, size_t cap, size_t *out_len,
                as_error *err)
{
    label_t labels[AS_MAX_LABELS];
    insn_t  insns[AS_MAX_INSTRUCTIONS];
    char    insn_name[AS_MAX_INSTRUCTIONS][NAME_MAX + 1];
    int     insn_line[AS_MAX_INSTRUCTIONS];
    char    buf[AS_MAX_SOURCE + 1];
    const char *p;
    int n_labels = 0;
    int n_insns = 0;
    int line_no = 0;
    int i;
    size_t src_len;

    if (out_len)
        *out_len = 0;
    if (err) {
        err->line = 0;
        err->code = 0;
    }
    if (src == 0 || out == 0 || out_len == 0 || err == 0)
        return -AS_EINVAL;

    src_len = strlen(src);
    if (src_len > AS_MAX_SOURCE) {
        err->line = 0;
        err->code = AS_EBIG;
        return -AS_EBIG;
    }

    /* ---------------- Pass 1: labels + per-line validation ---------------- */
    p = src;
    while (*p != '\0') {
        char *q;
        char *mn;
        char *tok[3];
        int ntok = 0;
        int plen = 0;
        int clen;
        int op;
        int shape;

        line_no++;
        get_line(p, &p, buf, &plen);
        q = buf;
        while (is_space(*q))
            q++;
        if (*q == '\0')
            continue;                               /* blank / comment-only */
        clen = plen - (int)(q - buf);

        /* Label line: 'name:' with nothing else on the line. */
        if (q[clen - 1] == ':') {
            char name[NAME_MAX + 1];
            int nlen = clen - 1;
            int li;

            if (nlen <= 0 || nlen > NAME_MAX) {
                err->line = line_no;
                err->code = AS_EINVAL;
                return -AS_EINVAL;
            }
            copy_name(name, q, nlen);
            if (!valid_name(name)) {
                err->line = line_no;
                err->code = AS_EINVAL;
                return -AS_EINVAL;
            }
            li = find_label(labels, n_labels, name);
            if (li >= 0) {
                err->line = line_no;
                err->code = AS_EDUPLABEL;
                return -AS_EDUPLABEL;
            }
            if (n_labels >= AS_MAX_LABELS) {
                err->line = line_no;
                err->code = AS_ENOSPC;
                return -AS_ENOSPC;
            }
            copy_name(labels[n_labels].name, name, nlen);
            labels[n_labels].pc = n_insns;
            n_labels++;
            continue;
        }

        /* Instruction line: isolate the mnemonic token. */
        mn = q;
        while (*q != '\0' && !is_space(*q))
            q++;
        if (*q != '\0') {
            *q = '\0';
            q++;
        }
        op = opcode_of(mn);
        if (op == 0) {
            err->line = line_no;
            err->code = AS_EINVAL;
            return -AS_EINVAL;
        }
        shape = shape_of(op);
        split_operands(q, tok, &ntok);
        for (i = 0; i < ntok; i++) {
            if (tok[i][0] == '\0') {     /* empty operand, e.g. "r0, ,5" */
                err->line = line_no;
                err->code = AS_EINVAL;
                return -AS_EINVAL;
            }
        }

        if (n_insns >= AS_MAX_INSTRUCTIONS) {
            err->line = line_no;
            err->code = AS_ENOSPC;
            return -AS_ENOSPC;
        }

        insn_line[n_insns] = line_no;
        insn_name[n_insns][0] = '\0';

        switch (shape) {
        case SH_NONE:
            if (ntok != 0) {
                err->line = line_no;
                err->code = AS_EINVAL;
                return -AS_EINVAL;
            }
            insns[n_insns].op = (unsigned char)op;
            insns[n_insns].rd = 0;
            insns[n_insns].rs = 0;
            insns[n_insns].imm = 0;
            break;
        case SH_REG: {
            int rd, rs;
            if (ntok != 2) {
                err->line = line_no;
                err->code = AS_EINVAL;
                return -AS_EINVAL;
            }
            rd = parse_reg(tok[0]);
            rs = parse_reg(tok[1]);
            if (rd < 0 || rs < 0) {
                err->line = line_no;
                err->code = AS_EBADREG;
                return -AS_EBADREG;
            }
            insns[n_insns].op = (unsigned char)op;
            insns[n_insns].rd = (unsigned char)rd;
            insns[n_insns].rs = (unsigned char)rs;
            insns[n_insns].imm = 0;
            break;
        }
        case SH_IMM: {
            int rd, imm;
            if (ntok != 2) {
                err->line = line_no;
                err->code = AS_EINVAL;
                return -AS_EINVAL;
            }
            rd = parse_reg(tok[0]);
            if (rd < 0) {
                err->line = line_no;
                err->code = AS_EBADREG;
                return -AS_EBADREG;
            }
            imm = parse_imm(tok[1]);
            if (imm < 0) {
                err->line = line_no;
                err->code = AS_ERANGE;
                return -AS_ERANGE;
            }
            insns[n_insns].op = (unsigned char)op;
            insns[n_insns].rd = (unsigned char)rd;
            insns[n_insns].rs = 0;
            insns[n_insns].imm = (unsigned char)imm;
            break;
        }
        case SH_BR: {
            int rd;
            if (ntok != 2) {
                err->line = line_no;
                err->code = AS_EINVAL;
                return -AS_EINVAL;
            }
            rd = parse_reg(tok[0]);
            if (rd < 0) {
                err->line = line_no;
                err->code = AS_EBADREG;
                return -AS_EBADREG;
            }
            if (!valid_name(tok[1])) {
                err->line = line_no;
                err->code = AS_EINVAL;
                return -AS_EINVAL;
            }
            strcpy(insn_name[n_insns], tok[1]);
            insns[n_insns].op = (unsigned char)op;
            insns[n_insns].rd = (unsigned char)rd;
            insns[n_insns].rs = 0;
            insns[n_insns].imm = 0;       /* resolved in pass 2 */
            break;
        }
        case SH_JMP:
            if (ntok != 1) {
                err->line = line_no;
                err->code = AS_EINVAL;
                return -AS_EINVAL;
            }
            if (!valid_name(tok[0])) {
                err->line = line_no;
                err->code = AS_EINVAL;
                return -AS_EINVAL;
            }
            strcpy(insn_name[n_insns], tok[0]);
            insns[n_insns].op = (unsigned char)op;
            insns[n_insns].rd = 0;
            insns[n_insns].rs = 0;
            insns[n_insns].imm = 0;       /* resolved in pass 2 */
            break;
        default:
            err->line = line_no;
            err->code = AS_EINVAL;
            return -AS_EINVAL;
        }
        n_insns++;
    }

    /* Output capacity is known only after all slots are counted. */
    if ((size_t)n_insns * 4u > cap) {
        err->line = 0;
        err->code = AS_ENOSPC;
        return -AS_ENOSPC;
    }

    /* ---------------- Pass 2: resolve branches and emit ---------------- */
    for (i = 0; i < n_insns; i++) {
        if (insns[i].op == 8 || insns[i].op == 9) {
            int li = find_label(labels, n_labels, insn_name[i]);
            int off;

            if (li < 0) {
                err->line = insn_line[i];
                err->code = AS_EUNDEF;
                return -AS_EUNDEF;
            }
            off = labels[li].pc - (i + 1);
            if (off < -128 || off > 127) {
                err->line = insn_line[i];
                err->code = AS_ERANGE;
                return -AS_ERANGE;
            }
            insns[i].imm = (unsigned char)off;   /* modulo-256, signed byte */
        }
    }

    for (i = 0; i < n_insns; i++) {
        out[i * 4 + 0] = insns[i].op;
        out[i * 4 + 1] = insns[i].rd;
        out[i * 4 + 2] = insns[i].rs;
        out[i * 4 + 3] = insns[i].imm;
    }
    *out_len = (size_t)n_insns * 4u;
    return 0;
}
