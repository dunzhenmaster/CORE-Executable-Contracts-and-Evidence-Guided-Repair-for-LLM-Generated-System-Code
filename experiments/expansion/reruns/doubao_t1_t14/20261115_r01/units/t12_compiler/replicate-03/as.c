#include <ctype.h>
#include <string.h>

#include "as.h"

/*
 * Tiny two-pass assembler (see SPEC.md).
 * Pass 1: tokenize every line, validate syntax/registers/immediates, build the
 *         label table (label -> instruction pc) and partially encoded insns.
 * Pass 2: resolve branch labels to signed 8-bit pc-relative offsets.
 * All storage is caller/stack memory; no allocation or I/O.
 */

typedef struct {
    const char *p;
    int len;
} tok_t;

typedef struct {
    unsigned char op;
    unsigned char rd;
    unsigned char rs;
    unsigned char imm;
    int line;
    int pc;
    int has_label;      /* nonzero for beqz/jmp: imm filled in pass 2 */
    tok_t label;
} insn_t;

typedef struct {
    char name[16];      /* 15 chars max + NUL */
    int pc;
} label_t;

static int fail(as_error *err, int line, int code)
{
    err->line = line;
    err->code = code;
    return -code;
}

static int is_ws(char c)
{
    return c == ' ' || c == '\t';
}

static tok_t trim_line(const char *s, int n)
{
    tok_t t;
    int b = 0, e = n;
    while (b < e && is_ws(s[b])) b++;
    while (e > b && is_ws(s[e - 1])) e--;
    t.p = s + b;
    t.len = e - b;
    return t;
}

static int tok_eq(tok_t t, const char *lit)
{
    size_t n = strlen(lit);
    return (size_t)t.len == n && memcmp(t.p, lit, n) == 0;
}

static int is_ident(tok_t t)
{
    int i;
    if (t.len < 1 || t.len > 15) return 0;
    if (!(isalpha((unsigned char)t.p[0]) || t.p[0] == '_')) return 0;
    for (i = 1; i < t.len; i++) {
        if (!(isalnum((unsigned char)t.p[i]) || t.p[i] == '_')) return 0;
    }
    return 1;
}

/* 1 = ok (*out set), 0 = malformed, -1 = out of 0..255 range */
static int parse_imm(tok_t t, int *out)
{
    int i, v = 0;
    if (t.len < 1) return 0;
    for (i = 0; i < t.len; i++) {
        char c = t.p[i];
        if (c < '0' || c > '9') return 0;
        v = v * 10 + (c - '0');
        if (v > 255) return -1;
    }
    *out = v;
    return 1;
}

/* 1 = ok (*out set), 0 = not r0..r7 */
static int parse_reg(tok_t t, int *out)
{
    if (t.len == 2 && t.p[0] == 'r' && t.p[1] >= '0' && t.p[1] <= '7') {
        *out = t.p[1] - '0';
        return 1;
    }
    return 0;
}

/* Split the operand portion on commas; rejects empty/whitespace-broken pieces. */
static int split_ops(const char *s, int n, tok_t *ops, int *nops)
{
    int i = 0, count = 0;
    while (i < n) {
        int start, end, k;
        while (i < n && is_ws(s[i])) i++;
        start = i;
        while (i < n && s[i] != ',') i++;
        end = i;
        while (end > start && is_ws(s[end - 1])) end--;
        if (end == start) return 0;                       /* empty operand */
        for (k = start; k < end; k++) {
            if (is_ws(s[k])) return 0;                   /* internal spaces */
        }
        if (count >= 3) return 0;
        ops[count].p = s + start;
        ops[count].len = end - start;
        count++;
        if (i < n) {                                     /* consumed a comma */
            i++;
            if (i >= n) return 0;                        /* trailing comma */
        }
    }
    *nops = count;
    return 1;
}

static int find_label(label_t *labels, int nlab, tok_t t)
{
    int i;
    for (i = 0; i < nlab; i++) {
        if ((size_t)t.len == strlen(labels[i].name) &&
            memcmp(t.p, labels[i].name, t.len) == 0) {
            return i;
        }
    }
    return -1;
}

int as_assemble(const char *src, unsigned char *out, size_t cap, size_t *out_len,
                as_error *err)
{
    insn_t insns[AS_MAX_INSTRUCTIONS];
    label_t labels[AS_MAX_LABELS];
    int ninsn = 0, nlab = 0;
    const char *p = src;
    int line_no = 1;

    err->line = 0;
    err->code = 0;
    *out_len = 0;

    if (strlen(src) > AS_MAX_SOURCE)
        return fail(err, 0, AS_EBIG);

    /* ---- Pass 1: lines, labels, per-line validation ---- */
    for (;;) {
        const char *e = p;
        int n, i;
        tok_t line, mn, ops[3];
        int nops = 0;
        insn_t *in;

        while (*e != '\0' && *e != '\n') e++;
        n = (int)(e - p);
        if (n > 0 && p[n - 1] == '\r') n--;
        for (i = 0; i < n; i++) {
            if (p[i] == ';') { n = i; break; }
        }
        line = trim_line(p, n);

        if (line.len > 0 && line.p[line.len - 1] == ':') {
            /* label line: `name:` and nothing else */
            tok_t name;
            int j;
            name.p = line.p;
            name.len = line.len - 1;
            if (!is_ident(name))
                return fail(err, line_no, AS_EINVAL);
            if (nlab >= AS_MAX_LABELS)
                return fail(err, line_no, AS_EBIG);
            for (j = 0; j < nlab; j++) {
                if ((size_t)name.len == strlen(labels[j].name) &&
                    memcmp(name.p, labels[j].name, name.len) == 0) {
                    return fail(err, line_no, AS_EDUPLABEL);
                }
            }
            memcpy(labels[nlab].name, name.p, name.len);
            labels[nlab].name[name.len] = '\0';
            labels[nlab].pc = ninsn;
            nlab++;
        } else if (line.len > 0) {
            /* instruction line */
            const char *r;
            int rn, k = 0, reg, val, rc;

            if (ninsn >= AS_MAX_INSTRUCTIONS)
                return fail(err, line_no, AS_EBIG);

            while (k < line.len && !is_ws(line.p[k])) k++;
            mn.p = line.p;
            mn.len = k;
            while (k < line.len && is_ws(line.p[k])) k++;
            r = line.p + k;
            rn = line.len - k;
            if (!split_ops(r, rn, ops, &nops))
                return fail(err, line_no, AS_EINVAL);

            in = &insns[ninsn];
            in->op = in->rd = in->rs = in->imm = 0;
            in->line = line_no;
            in->pc = ninsn;
            in->has_label = 0;

            if (tok_eq(mn, "li") || tok_eq(mn, "ld") || tok_eq(mn, "st")) {
                if (nops != 2)
                    return fail(err, line_no, AS_EINVAL);
                if (!parse_reg(ops[0], &reg))
                    return fail(err, line_no, AS_EBADREG);
                rc = parse_imm(ops[1], &val);
                if (rc == 0)
                    return fail(err, line_no, AS_EINVAL);
                if (rc < 0)
                    return fail(err, line_no, AS_ERANGE);
                in->rd = (unsigned char)reg;
                in->imm = (unsigned char)val;
                if (tok_eq(mn, "li")) in->op = 1;
                else if (tok_eq(mn, "ld")) in->op = 6;
                else in->op = 7;
            } else if (tok_eq(mn, "add") || tok_eq(mn, "sub") ||
                       tok_eq(mn, "and") || tok_eq(mn, "or")) {
                int reg2;
                if (nops != 2)
                    return fail(err, line_no, AS_EINVAL);
                if (!parse_reg(ops[0], &reg))
                    return fail(err, line_no, AS_EBADREG);
                if (!parse_reg(ops[1], &reg2))
                    return fail(err, line_no, AS_EBADREG);
                in->rd = (unsigned char)reg;
                in->rs = (unsigned char)reg2;
                if (tok_eq(mn, "add")) in->op = 2;
                else if (tok_eq(mn, "sub")) in->op = 3;
                else if (tok_eq(mn, "and")) in->op = 4;
                else in->op = 5;
            } else if (tok_eq(mn, "beqz")) {
                if (nops != 2)
                    return fail(err, line_no, AS_EINVAL);
                if (!parse_reg(ops[0], &reg))
                    return fail(err, line_no, AS_EBADREG);
                if (!is_ident(ops[1]))
                    return fail(err, line_no, AS_EINVAL);
                in->op = 8;
                in->rd = (unsigned char)reg;
                in->has_label = 1;
                in->label = ops[1];
            } else if (tok_eq(mn, "jmp")) {
                if (nops != 1)
                    return fail(err, line_no, AS_EINVAL);
                if (!is_ident(ops[0]))
                    return fail(err, line_no, AS_EINVAL);
                in->op = 9;
                in->has_label = 1;
                in->label = ops[0];
            } else if (tok_eq(mn, "halt")) {
                if (nops != 0)
                    return fail(err, line_no, AS_EINVAL);
                in->op = 10;
            } else {
                return fail(err, line_no, AS_EINVAL);
            }
            ninsn++;
        }

        if (*e == '\0') break;
        p = e + 1;
        line_no++;
    }

    /* ---- Pass 2: resolve branch labels ---- */
    {
        int i;
        for (i = 0; i < ninsn; i++) {
            insn_t *in = &insns[i];
            if (!in->has_label) continue;
            {
                int j = find_label(labels, nlab, in->label);
                int offset;
                if (j < 0)
                    return fail(err, in->line, AS_EUNDEF);
                offset = labels[j].pc - (in->pc + 1);
                if (offset < -128 || offset > 127)
                    return fail(err, in->line, AS_ERANGE);
                in->imm = (unsigned char)(offset & 0xFF);
            }
        }
    }

    if (cap < (size_t)ninsn * 4u)
        return fail(err, 0, AS_ENOSPC);

    {
        int i;
        for (i = 0; i < ninsn; i++) {
            out[i * 4 + 0] = insns[i].op;
            out[i * 4 + 1] = insns[i].rd;
            out[i * 4 + 2] = insns[i].rs;
            out[i * 4 + 3] = insns[i].imm;
        }
    }
    *out_len = (size_t)ninsn * 4u;
    return 0;
}
