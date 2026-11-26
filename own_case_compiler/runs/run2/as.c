#include "as.h"

#include <string.h>

/*
 * Tiny deterministic two-pass assembler.
 *
 * Pass 1: walk the source line by line, record label definitions and decode
 *         each instruction into a fixed-size record table.
 * Pass 2: resolve label operands, check branch offsets and the output
 *         capacity, then emit the encoded instruction stream.
 *
 * All state lives in module statics (no allocation, no I/O).
 */

#define AS_LABEL_MAXLEN 15
#define AS_REF_MAXLEN   15
#define AS_MAX_TOKENS   4

typedef struct {
    unsigned char op;
    unsigned char rd;
    unsigned char rs;
    unsigned char imm;
    int line;
    char ref[AS_REF_MAXLEN + 1];   /* non-empty only for beqz/jmp */
} instr_rec;

typedef struct {
    char name[AS_LABEL_MAXLEN + 1];
    int pc;
} label_rec;

static instr_rec s_instr[AS_MAX_INSTRUCTIONS];
static label_rec s_label[AS_MAX_LABELS];
static int s_ninstr;
static int s_nlabel;
static unsigned char s_code[AS_OUT_BYTES];

static int is_ws(char c)
{
    return c == ' ' || c == '\t';
}

static int is_name_start(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

static int is_name_char(char c)
{
    return is_name_start(c) || (c >= '0' && c <= '9');
}

static void trim_range(const char *s, size_t *off, size_t *len)
{
    size_t a = *off;
    size_t b = *off + *len;

    while (a < b && is_ws(s[a]))
        a++;
    while (b > a && is_ws(s[b - 1]))
        b--;
    *off = a;
    *len = b - a;
}

static int name_valid(const char *s, size_t n)
{
    size_t i;

    if (n == 0 || n > AS_LABEL_MAXLEN)
        return 0;
    if (!is_name_start(s[0]))
        return 0;
    for (i = 1; i < n; i++) {
        if (!is_name_char(s[i]))
            return 0;
    }
    return 1;
}

static int word_is(const char *s, size_t n, const char *w)
{
    size_t wl = strlen(w);

    return n == wl && memcmp(s, w, wl) == 0;
}

static int parse_reg(const char *s, size_t n, unsigned char *reg)
{
    if (n != 2 || s[0] != 'r' || s[1] < '0' || s[1] > '7')
        return AS_EBADREG;
    *reg = (unsigned char)(s[1] - '0');
    return 0;
}

static int parse_imm(const char *s, size_t n, unsigned char *val)
{
    size_t i = 0;
    unsigned long v = 0;
    int neg = 0;
    int big = 0;

    if (n == 0)
        return AS_EINVAL;
    if (s[0] == '+' || s[0] == '-') {
        neg = (s[0] == '-');
        i = 1;
    }
    if (i == n)
        return AS_EINVAL;
    for (; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return AS_EINVAL;
        if (!big) {
            v = v * 10UL + (unsigned long)(s[i] - '0');
            if (v > 255UL)
                big = 1;
        }
    }
    if (big || (neg && v != 0UL))
        return AS_ERANGE;
    *val = (unsigned char)v;
    return 0;
}

/* Split the argument text on commas, trimming spaces/tabs around tokens.
 * Returns the token count, or (size_t)-1 when there are too many tokens. */
static size_t split_args(const char *s, size_t n, const char *tok[],
                         size_t tlen[])
{
    size_t count = 0;
    size_t start = 0;
    size_t i;

    for (i = 0; i <= n; i++) {
        if (i == n || s[i] == ',') {
            size_t off = start;
            size_t len = i - start;

            if (count == AS_MAX_TOKENS)
                return (size_t)-1;
            trim_range(s, &off, &len);
            tok[count] = s + off;
            tlen[count] = len;
            count++;
            start = i + 1;
        }
    }
    return count;
}

static int add_label(const char *name, size_t n, int pc)
{
    int i;

    for (i = 0; i < s_nlabel; i++) {
        if (strlen(s_label[i].name) == n &&
            memcmp(s_label[i].name, name, n) == 0)
            return AS_EDUPLABEL;
    }
    if (s_nlabel >= AS_MAX_LABELS)
        return AS_EBIG;
    memcpy(s_label[s_nlabel].name, name, n);
    s_label[s_nlabel].name[n] = '\0';
    s_label[s_nlabel].pc = pc;
    s_nlabel++;
    return 0;
}

static int add_instr(const instr_rec *rec)
{
    if (s_ninstr >= AS_MAX_INSTRUCTIONS)
        return AS_EBIG;
    s_instr[s_ninstr] = *rec;
    s_ninstr++;
    return 0;
}

/* Parse one non-empty, comment-free, trimmed line. Returns 0 or AS_E*. */
static int parse_statement(const char *s, size_t n, int line)
{
    size_t i;
    size_t mlen;
    size_t roff;
    size_t nargs;
    size_t want;
    int op;
    int kind;
    int rc;
    const char *tok[AS_MAX_TOKENS];
    size_t tlen[AS_MAX_TOKENS];
    instr_rec rec;

    /* A line whose last character is ':' must be a bare label. */
    if (s[n - 1] == ':') {
        size_t nl = n - 1;

        for (i = 0; i < nl; i++) {
            if (is_ws(s[i]) || s[i] == ':')
                return AS_EINVAL;
        }
        if (!name_valid(s, nl))
            return AS_EINVAL;
        return add_label(s, nl, s_ninstr);
    }
    /* A colon anywhere else is a syntax error. */
    if (memchr(s, ':', n) != NULL)
        return AS_EINVAL;

    mlen = 0;
    while (mlen < n && !is_ws(s[mlen]))
        mlen++;

    if (word_is(s, mlen, "halt")) {
        op = 10;
        kind = 0;
    } else if (word_is(s, mlen, "li")) {
        op = 1;
        kind = 1;
    } else if (word_is(s, mlen, "add")) {
        op = 2;
        kind = 2;
    } else if (word_is(s, mlen, "sub")) {
        op = 3;
        kind = 2;
    } else if (word_is(s, mlen, "and")) {
        op = 4;
        kind = 2;
    } else if (word_is(s, mlen, "or")) {
        op = 5;
        kind = 2;
    } else if (word_is(s, mlen, "ld")) {
        op = 6;
        kind = 1;
    } else if (word_is(s, mlen, "st")) {
        op = 7;
        kind = 1;
    } else if (word_is(s, mlen, "beqz")) {
        op = 8;
        kind = 3;
    } else if (word_is(s, mlen, "jmp")) {
        op = 9;
        kind = 4;
    } else {
        return AS_EINVAL;
    }

    roff = mlen;
    while (roff < n && is_ws(s[roff]))
        roff++;

    nargs = 0;
    if (roff < n) {
        nargs = split_args(s + roff, n - roff, tok, tlen);
        if (nargs == (size_t)-1)
            return AS_EINVAL;
        for (i = 0; i < nargs; i++) {
            if (tlen[i] == 0)
                return AS_EINVAL;
        }
    }

    want = (kind == 0) ? 0 : ((kind == 4) ? 1 : 2);
    if (nargs != want)
        return AS_EINVAL;

    memset(&rec, 0, sizeof rec);
    rec.op = (unsigned char)op;
    rec.line = line;

    switch (kind) {
    case 0: /* halt */
        break;
    case 1: { /* li/ld/st: rd, imm */
        unsigned char rd = 0;
        unsigned char imm = 0;

        rc = parse_reg(tok[0], tlen[0], &rd);
        if (rc != 0)
            return rc;
        rc = parse_imm(tok[1], tlen[1], &imm);
        if (rc != 0)
            return rc;
        rec.rd = rd;
        rec.imm = imm;
        break;
    }
    case 2: { /* add/sub/and/or: rd, rs */
        unsigned char rd = 0;
        unsigned char rs = 0;

        rc = parse_reg(tok[0], tlen[0], &rd);
        if (rc != 0)
            return rc;
        rc = parse_reg(tok[1], tlen[1], &rs);
        if (rc != 0)
            return rc;
        rec.rd = rd;
        rec.rs = rs;
        break;
    }
    case 3: { /* beqz: rd, label */
        unsigned char rd = 0;

        rc = parse_reg(tok[0], tlen[0], &rd);
        if (rc != 0)
            return rc;
        rec.rd = rd;
        if (tlen[1] > AS_REF_MAXLEN)
            return AS_EUNDEF;
        memcpy(rec.ref, tok[1], tlen[1]);
        rec.ref[tlen[1]] = '\0';
        break;
    }
    default: /* jmp: label */
        if (tlen[0] > AS_REF_MAXLEN)
            return AS_EUNDEF;
        memcpy(rec.ref, tok[0], tlen[0]);
        rec.ref[tlen[0]] = '\0';
        break;
    }

    return add_instr(&rec);
}

int as_assemble(const char *src, unsigned char *out, size_t cap, size_t *out_len,
                as_error *err)
{
    size_t len;
    size_t pos;
    int line_no;
    int rc = 0;
    int fail_line = 0;

    s_ninstr = 0;
    s_nlabel = 0;

    if (out_len == NULL) {
        if (err != NULL) {
            err->line = 0;
            err->code = AS_EINVAL;
        }
        return -AS_EINVAL;
    }
    *out_len = 0;

    if (src == NULL) {
        if (err != NULL) {
            err->line = 0;
            err->code = AS_EINVAL;
        }
        return -AS_EINVAL;
    }

    len = strlen(src);
    if (len > AS_MAX_SOURCE) {
        if (err != NULL) {
            err->line = 0;
            err->code = AS_EBIG;
        }
        return -AS_EBIG;
    }

    /* Pass 1: labels and instruction decoding. */
    pos = 0;
    line_no = 1;
    while (pos <= len) {
        size_t end = pos;
        size_t a;
        size_t b;

        while (end < len && src[end] != '\n')
            end++;
        a = pos;
        b = end;
        if (b > a && src[b - 1] == '\r')
            b--;
        {
            size_t i;

            for (i = a; i < b; i++) {
                if (src[i] == ';') {
                    b = i;
                    break;
                }
            }
        }
        while (a < b && is_ws(src[a]))
            a++;
        while (b > a && is_ws(src[b - 1]))
            b--;
        if (a < b) {
            rc = parse_statement(src + a, b - a, line_no);
            if (rc != 0) {
                fail_line = line_no;
                goto fail;
            }
        }
        if (end == len)
            break;
        pos = end + 1;
        line_no++;
    }

    if (cap < (size_t)s_ninstr * 4u) {
        rc = AS_ENOSPC;
        fail_line = 0;
        goto fail;
    }
    if (out == NULL && s_ninstr > 0) {
        rc = AS_EINVAL;
        fail_line = 0;
        goto fail;
    }

    /* Pass 2: resolve label operands and emit bytes. */
    {
        int i;

        for (i = 0; i < s_ninstr; i++) {
            const instr_rec *r = &s_instr[i];
            unsigned char imm = r->imm;

            if (r->ref[0] != '\0') {
                int target = -1;
                int j;

                for (j = 0; j < s_nlabel; j++) {
                    if (strcmp(s_label[j].name, r->ref) == 0) {
                        target = s_label[j].pc;
                        break;
                    }
                }
                if (target < 0) {
                    rc = AS_EUNDEF;
                    fail_line = r->line;
                    goto fail;
                }
                {
                    int off = target - (i + 1);

                    if (off < -128 || off > 127) {
                        rc = AS_ERANGE;
                        fail_line = r->line;
                        goto fail;
                    }
                    imm = (unsigned char)(off & 0xFF);
                }
            }
            s_code[i * 4 + 0] = r->op;
            s_code[i * 4 + 1] = r->rd;
            s_code[i * 4 + 2] = r->rs;
            s_code[i * 4 + 3] = imm;
        }
    }

    if (s_ninstr > 0)
        memcpy(out, s_code, (size_t)s_ninstr * 4u);
    *out_len = (size_t)s_ninstr * 4u;
    return 0;

fail:
    *out_len = 0;
    if (err != NULL) {
        err->line = fail_line;
        err->code = rc;
    }
    return -rc;
}
