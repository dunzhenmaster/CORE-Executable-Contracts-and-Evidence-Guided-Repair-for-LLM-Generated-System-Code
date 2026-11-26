#include "as.h"

#include <string.h>

/*
 * Tiny two-pass assembler (see SPEC.md).
 *
 * Pass 1 walks every source line, validating syntax, collecting labels with
 * their instruction PC, and decoding each instruction into a descriptor
 * (label operands are kept by name). Pass 2 resolves label names to signed
 * relative offsets and emits the 4-byte encodings. All storage is fixed-size
 * and stack-allocated: no heap, threads, signals, or I/O.
 */

#define AS_NAME_LEN 16          /* 15 significant chars plus NUL */
#define AS_MNEM_LEN 16
#define AS_MAX_OPS  3

typedef struct {
    char name[AS_NAME_LEN];
    int  pc;
} as_label;

typedef struct {
    int  op;
    int  rd;
    int  rs;
    int  imm;                   /* raw immediate, or resolved branch byte */
    int  is_label;              /* nonzero: imm comes from lname resolution */
    int  line;                  /* 1-based source line of this instruction */
    char lname[AS_NAME_LEN];
} as_insn;

static int as_fail(as_error *e, int line, int code)
{
    e->line = line;
    e->code = code;
    return -code;
}

static int as_is_id_start(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int as_is_id_char(char c)
{
    return as_is_id_start(c) || (c >= '0' && c <= '9');
}

static int as_is_ws(char c)
{
    return c == ' ' || c == '\t';
}

static int as_valid_name(const char *s)
{
    size_t n = strlen(s);
    size_t i;

    if (n == 0 || n > 15)
        return 0;
    if (!as_is_id_start(s[0]))
        return 0;
    for (i = 1; i < n; i++) {
        if (!as_is_id_char(s[i]))
            return 0;
    }
    return 1;
}

/* Trim leading/trailing spaces and tabs in place; returns the new start. */
static char *as_trim(char *s)
{
    char *end;

    while (as_is_ws(*s))
        s++;
    end = s + strlen(s);
    while (end > s && as_is_ws(end[-1]))
        end--;
    *end = '\0';
    return s;
}

/*
 * Split an operand string on commas into trimmed tokens. Returns 0 on success
 * with *count set, or -1 if a segment is empty (e.g. trailing comma) or there
 * are too many operands.
 */
static int as_split_ops(char *s, char *ops[], int max, int *count)
{
    int n = 0;
    char *p = s;

    if (*as_trim(p) == '\0') {
        *count = 0;
        return 0;
    }
    for (;;) {
        char *comma = strchr(p, ',');
        char *tok;

        if (n >= max)
            return -1;
        if (comma)
            *comma = '\0';
        tok = as_trim(p);
        if (*tok == '\0')
            return -1;
        ops[n++] = tok;
        if (!comma)
            break;
        p = comma + 1;
    }
    *count = n;
    return 0;
}

/* r0..r7 only; anything else is a bad register. */
static int as_parse_reg(const char *t, int *r)
{
    if (t[0] != 'r' || t[1] < '0' || t[1] > '7' || t[2] != '\0')
        return -1;
    *r = t[1] - '0';
    return 0;
}

/* Decimal 0..255. Returns 0, AS_EINVAL (not digits/empty), or AS_ERANGE. */
static int as_parse_imm(const char *t, int *v)
{
    unsigned long val = 0;
    int i;

    if (t[0] == '\0')
        return AS_EINVAL;
    for (i = 0; t[i] != '\0'; i++) {
        if (t[i] < '0' || t[i] > '9')
            return AS_EINVAL;
        val = val * 10UL + (unsigned long)(t[i] - '0');
    }
    if (val > 255UL)
        return AS_ERANGE;
    *v = (int)val;
    return 0;
}

/* Decode one instruction line; descriptor is filled only on success. */
static int as_parse_insn(char *s, int lineno, as_insn *in)
{
    char mnem[AS_MNEM_LEN];
    char *p = s;
    char *ops[AS_MAX_OPS];
    int nops = 0;
    int k = 0;
    int rc;

    while (*p >= 'a' && *p <= 'z') {
        if (k < AS_MNEM_LEN - 1)
            mnem[k++] = *p;
        p++;
    }
    mnem[k] = '\0';
    if (k == 0 || (*p != '\0' && !as_is_ws(*p)))
        return AS_EINVAL;

    if (as_split_ops(p, ops, AS_MAX_OPS, &nops) != 0)
        return AS_EINVAL;

    memset(in, 0, sizeof(*in));
    in->line = lineno;

    if (strcmp(mnem, "li") == 0 || strcmp(mnem, "ld") == 0 ||
        strcmp(mnem, "st") == 0) {
        int imm;
        if (nops != 2)
            return AS_EINVAL;
        if (as_parse_reg(ops[0], &in->rd) != 0)
            return AS_EBADREG;
        rc = as_parse_imm(ops[1], &imm);
        if (rc != 0)
            return rc;
        in->imm = imm;
        if (strcmp(mnem, "li") == 0)
            in->op = 1;
        else if (strcmp(mnem, "ld") == 0)
            in->op = 6;
        else
            in->op = 7;            /* st */
    } else if (strcmp(mnem, "add") == 0 || strcmp(mnem, "sub") == 0 ||
               strcmp(mnem, "and") == 0 || strcmp(mnem, "or") == 0) {
        if (nops != 2)
            return AS_EINVAL;
        if (as_parse_reg(ops[0], &in->rd) != 0)
            return AS_EBADREG;
        if (as_parse_reg(ops[1], &in->rs) != 0)
            return AS_EBADREG;
        if (strcmp(mnem, "add") == 0)
            in->op = 2;
        else if (strcmp(mnem, "sub") == 0)
            in->op = 3;
        else if (strcmp(mnem, "and") == 0)
            in->op = 4;
        else
            in->op = 5;            /* or */
    } else if (strcmp(mnem, "beqz") == 0) {
        if (nops != 2)
            return AS_EINVAL;
        if (as_parse_reg(ops[0], &in->rd) != 0)
            return AS_EBADREG;
        if (!as_valid_name(ops[1]))
            return AS_EINVAL;
        strcpy(in->lname, ops[1]);
        in->is_label = 1;
        in->op = 8;
    } else if (strcmp(mnem, "jmp") == 0) {
        if (nops != 1)
            return AS_EINVAL;
        if (!as_valid_name(ops[0]))
            return AS_EINVAL;
        strcpy(in->lname, ops[0]);
        in->is_label = 1;
        in->op = 9;
    } else if (strcmp(mnem, "halt") == 0) {
        if (nops != 0)
            return AS_EINVAL;
        in->op = 10;
    } else {
        return AS_EINVAL;
    }
    return 0;
}

int as_assemble(const char *src, unsigned char *out, size_t cap,
                size_t *out_len, as_error *err)
{
    char buf[AS_MAX_SOURCE + 1];
    as_label labels[AS_MAX_LABELS];
    as_insn insns[AS_MAX_INSTRUCTIONS];
    int nlabels = 0;
    int nins = 0;
    size_t srclen;
    int lineno = 0;
    char *line;
    char *next;
    int i;

    err->line = 0;
    err->code = 0;
    *out_len = 0;

    srclen = strlen(src);
    if (srclen > AS_MAX_SOURCE)
        return as_fail(err, 0, AS_EBIG);
    memcpy(buf, src, srclen + 1);

    /* Pass 1: lines -> labels + decoded instruction descriptors. */
    line = buf;
    for (;;) {
        char *semi;
        char *s;
        size_t ll;

        lineno++;
        next = strchr(line, '\n');
        if (next)
            *next++ = '\0';

        ll = strlen(line);
        if (ll > 0 && line[ll - 1] == '\r')
            line[ll - 1] = '\0';

        semi = strchr(line, ';');
        if (semi)
            *semi = '\0';
        s = as_trim(line);

        if (*s != '\0') {
            size_t slen = strlen(s);
            if (s[slen - 1] == ':') {
                /* Label line: "name:" and nothing else. */
                s[slen - 1] = '\0';
                if (!as_valid_name(s))
                    return as_fail(err, lineno, AS_EINVAL);
                for (i = 0; i < nlabels; i++) {
                    if (strcmp(labels[i].name, s) == 0)
                        return as_fail(err, lineno, AS_EDUPLABEL);
                }
                if (nlabels >= AS_MAX_LABELS)
                    return as_fail(err, lineno, AS_EBIG);
                strcpy(labels[nlabels].name, s);
                labels[nlabels].pc = nins;
                nlabels++;
            } else {
                int rc;
                if (nins >= AS_MAX_INSTRUCTIONS)
                    return as_fail(err, lineno, AS_EBIG);
                rc = as_parse_insn(s, lineno, &insns[nins]);
                if (rc != 0)
                    return as_fail(err, lineno, rc);
                nins++;
            }
        }

        if (!next)
            break;
        line = next;
    }

    /* Output capacity is checked before any byte is written. */
    if (cap < (size_t)nins * 4u)
        return as_fail(err, 0, AS_ENOSPC);

    /* Pass 2: resolve labels and emit. */
    for (i = 0; i < nins; i++) {
        as_insn *in = &insns[i];
        int imm = in->imm;

        if (in->is_label) {
            int target = -1;
            int off;
            int j;

            for (j = 0; j < nlabels; j++) {
                if (strcmp(labels[j].name, in->lname) == 0) {
                    target = labels[j].pc;
                    break;
                }
            }
            if (target < 0)
                return as_fail(err, in->line, AS_EUNDEF);
            off = target - (i + 1);
            if (off < -128 || off > 127)
                return as_fail(err, in->line, AS_ERANGE);
            imm = off & 0xFF;
        }

        out[4 * i + 0] = (unsigned char)in->op;
        out[4 * i + 1] = (unsigned char)in->rd;
        out[4 * i + 2] = (unsigned char)in->rs;
        out[4 * i + 3] = (unsigned char)imm;
    }

    *out_len = (size_t)nins * 4u;
    return 0;
}
