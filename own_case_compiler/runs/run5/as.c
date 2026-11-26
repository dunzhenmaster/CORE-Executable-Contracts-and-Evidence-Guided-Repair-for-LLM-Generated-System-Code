#include "as.h"

#include <string.h>

#define NAME_MAX_LEN 15

typedef struct {
    char name[NAME_MAX_LEN + 1];
    int pc;
} label_entry;

typedef struct {
    int opcode;
    int rd;
    int rs;
    int imm;
    char lname[NAME_MAX_LEN + 1];
    int line;
} ins_entry;

typedef struct {
    const char *s;
    size_t len;
} token;

enum {
    KIND_NONE,
    KIND_REG_IMM,
    KIND_REG_REG,
    KIND_REG_LABEL,
    KIND_LABEL
};

typedef struct {
    const char *name;
    int opcode;
    int kind;
} mnemonic_entry;

static const mnemonic_entry g_mnemonics[] = {
    { "li",   1,  KIND_REG_IMM   },
    { "add",  2,  KIND_REG_REG   },
    { "sub",  3,  KIND_REG_REG   },
    { "and",  4,  KIND_REG_REG   },
    { "or",   5,  KIND_REG_REG   },
    { "ld",   6,  KIND_REG_IMM   },
    { "st",   7,  KIND_REG_IMM   },
    { "beqz", 8,  KIND_REG_LABEL },
    { "jmp",  9,  KIND_LABEL     },
    { "halt", 10, KIND_NONE      }
};

static label_entry g_labels[AS_MAX_LABELS];
static int g_nlabels;
static ins_entry g_ins[AS_MAX_INSTRUCTIONS];
static int g_nins;
static unsigned char g_enc[AS_OUT_BYTES];
static char g_line[AS_MAX_SOURCE + 1];

static int set_error(as_error *err, int line, int code)
{
    if (err != NULL) {
        err->line = line;
        err->code = code;
    }
    return -code;
}

static int is_hspace(char c)
{
    return c == ' ' || c == '\t';
}

static int is_digit_c(char c)
{
    return c >= '0' && c <= '9';
}

static int is_alpha_c(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static int is_name_start(char c)
{
    return is_alpha_c(c) || c == '_';
}

static int is_name_char(char c)
{
    return is_alpha_c(c) || is_digit_c(c) || c == '_';
}

static int valid_name(const char *s, size_t len)
{
    size_t i;

    if (len == 0 || len > (size_t)NAME_MAX_LEN)
        return 0;
    if (!is_name_start(s[0]))
        return 0;
    for (i = 1; i < len; i++) {
        if (!is_name_char(s[i]))
            return 0;
    }
    return 1;
}

static int find_label_n(const char *name, size_t len)
{
    int i;

    for (i = 0; i < g_nlabels; i++) {
        if (strlen(g_labels[i].name) == len &&
            memcmp(g_labels[i].name, name, len) == 0)
            return i;
    }
    return -1;
}

static void skip_space(const char **pp)
{
    while (is_hspace(**pp))
        (*pp)++;
}

static int parse_reg(token t)
{
    if (t.len != 2 || t.s[0] != 'r' || t.s[1] < '0' || t.s[1] > '7')
        return -1;
    return t.s[1] - '0';
}

static int parse_imm(token t, int *out)
{
    size_t i = 0;
    int neg = 0;
    long v = 0;

    if (t.len == 0)
        return AS_EINVAL;

    if (t.s[0] == '+' || t.s[0] == '-') {
        neg = (t.s[0] == '-');
        i = 1;
    }
    if (i >= t.len)
        return AS_EINVAL;

    for (; i < t.len; i++) {
        if (!is_digit_c(t.s[i]))
            return AS_EINVAL;
        if (v <= 1000000L)
            v = v * 10 + (long)(t.s[i] - '0');
    }

    if (neg)
        v = -v;
    if (v < 0 || v > 255)
        return AS_ERANGE;

    *out = (int)v;
    return 0;
}

static int parse_operands(const char *s, token ops[2], int nops)
{
    const char *p = s;
    int i;

    for (i = 0; i < nops; i++) {
        skip_space(&p);
        if (*p == '\0' || *p == ',')
            return AS_EINVAL;

        ops[i].s = p;
        while (*p != '\0' && *p != ',' && !is_hspace(*p))
            p++;
        ops[i].len = (size_t)(p - ops[i].s);

        skip_space(&p);
        if (i + 1 < nops) {
            if (*p != ',')
                return AS_EINVAL;
            p++;
        }
    }

    skip_space(&p);
    if (*p != '\0')
        return AS_EINVAL;
    return 0;
}

static int parse_label_line(const char *name, size_t len)
{
    if (!valid_name(name, len))
        return AS_EINVAL;
    if (find_label_n(name, len) >= 0)
        return AS_EDUPLABEL;
    if (g_nlabels >= AS_MAX_LABELS)
        return AS_EBIG;

    memcpy(g_labels[g_nlabels].name, name, len);
    g_labels[g_nlabels].name[len] = '\0';
    g_labels[g_nlabels].pc = g_nins;
    g_nlabels++;
    return 0;
}

static int parse_instruction(const char *line, int lineno)
{
    const char *p = line;
    const char *mstart;
    size_t mlen;
    const mnemonic_entry *def = NULL;
    size_t k;
    token ops[2];
    int nops;
    int rc;
    ins_entry ins;

    mstart = p;
    while (*p != '\0' && !is_hspace(*p))
        p++;
    mlen = (size_t)(p - mstart);

    for (k = 0; k < sizeof g_mnemonics / sizeof g_mnemonics[0]; k++) {
        if (strlen(g_mnemonics[k].name) == mlen &&
            memcmp(g_mnemonics[k].name, mstart, mlen) == 0) {
            def = &g_mnemonics[k];
            break;
        }
    }
    if (def == NULL)
        return AS_EINVAL;

    nops = (def->kind == KIND_NONE) ? 0 : (def->kind == KIND_LABEL ? 1 : 2);
    rc = parse_operands(p, ops, nops);
    if (rc != 0)
        return rc;

    memset(&ins, 0, sizeof ins);
    ins.opcode = def->opcode;
    ins.line = lineno;

    if (def->kind == KIND_REG_IMM) {
        int r = parse_reg(ops[0]);
        int imm;

        if (r < 0)
            return AS_EBADREG;
        rc = parse_imm(ops[1], &imm);
        if (rc != 0)
            return rc;
        ins.rd = r;
        ins.imm = imm;
    } else if (def->kind == KIND_REG_REG) {
        int rd = parse_reg(ops[0]);
        int rs = parse_reg(ops[1]);

        if (rd < 0 || rs < 0)
            return AS_EBADREG;
        ins.rd = rd;
        ins.rs = rs;
    } else if (def->kind == KIND_REG_LABEL) {
        int r = parse_reg(ops[0]);

        if (r < 0)
            return AS_EBADREG;
        if (!valid_name(ops[1].s, ops[1].len))
            return AS_EINVAL;
        ins.rd = r;
        memcpy(ins.lname, ops[1].s, ops[1].len);
        ins.lname[ops[1].len] = '\0';
    } else if (def->kind == KIND_LABEL) {
        if (!valid_name(ops[0].s, ops[0].len))
            return AS_EINVAL;
        memcpy(ins.lname, ops[0].s, ops[0].len);
        ins.lname[ops[0].len] = '\0';
    }

    if (g_nins >= AS_MAX_INSTRUCTIONS)
        return AS_EBIG;

    g_ins[g_nins] = ins;
    g_nins++;
    return 0;
}

static int parse_line(const char *line, size_t len, int lineno)
{
    char *b = g_line;
    char *semi;
    size_t start;
    size_t end;

    memcpy(b, line, len);
    b[len] = '\0';

    semi = memchr(b, ';', len);
    if (semi != NULL) {
        *semi = '\0';
        len = (size_t)(semi - b);
    }

    start = 0;
    end = len;
    while (start < end && is_hspace(b[start]))
        start++;
    while (end > start && is_hspace(b[end - 1]))
        end--;
    b[end] = '\0';

    if (start == end)
        return 0;

    if (b[end - 1] == ':')
        return parse_label_line(b + start, end - 1 - start);

    return parse_instruction(b + start, lineno);
}

int as_assemble(const char *src, unsigned char *out, size_t cap, size_t *out_len,
                as_error *err)
{
    size_t srclen;
    const char *p;
    int lineno = 0;
    int rc;
    size_t need;
    int i;

    if (err != NULL) {
        err->line = 0;
        err->code = 0;
    }
    if (out_len != NULL)
        *out_len = 0;

    if (src == NULL || out_len == NULL)
        return set_error(err, 0, AS_EINVAL);

    srclen = strlen(src);
    if (srclen > (size_t)AS_MAX_SOURCE)
        return set_error(err, 0, AS_EBIG);

    g_nlabels = 0;
    g_nins = 0;
    memset(g_enc, 0, sizeof g_enc);

    p = src;
    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t len = (nl != NULL) ? (size_t)(nl - p) : strlen(p);

        if (len > 0 && p[len - 1] == '\r')
            len--;
        lineno++;

        rc = parse_line(p, len, lineno);
        if (rc != 0)
            return set_error(err, lineno, rc);

        if (nl == NULL)
            break;
        p = nl + 1;
    }

    for (i = 0; i < g_nins; i++) {
        const ins_entry *ins = &g_ins[i];
        unsigned char *e = &g_enc[(size_t)i * 4];

        if (ins->opcode == 8 || ins->opcode == 9) {
            int li = find_label_n(ins->lname, strlen(ins->lname));
            int off;

            if (li < 0)
                return set_error(err, ins->line, AS_EUNDEF);
            off = g_labels[li].pc - (i + 1);
            if (off < -128 || off > 127)
                return set_error(err, ins->line, AS_ERANGE);

            e[0] = (unsigned char)ins->opcode;
            e[1] = (unsigned char)ins->rd;
            e[2] = 0;
            e[3] = (unsigned char)(off & 0xFF);
        } else {
            e[0] = (unsigned char)ins->opcode;
            e[1] = (unsigned char)ins->rd;
            e[2] = (unsigned char)ins->rs;
            e[3] = (unsigned char)ins->imm;
        }
    }

    need = (size_t)g_nins * 4;
    if (cap < need)
        return set_error(err, 0, AS_ENOSPC);
    if (need > 0) {
        if (out == NULL)
            return set_error(err, 0, AS_EINVAL);
        memcpy(out, g_enc, need);
    }

    *out_len = need;
    return 0;
}
