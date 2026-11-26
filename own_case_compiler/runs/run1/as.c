/*
 * as.c -- tiny two-pass assembler for the language described in task/SPEC.md.
 *
 * No dynamic memory, no I/O, no threads.  All state lives in fixed-size
 * module tables so the assembler is deterministic.
 */

#include "as.h"

#include <string.h>

#define AS_MAX_NAME 15

typedef struct {
    char name[AS_MAX_NAME + 1];
    int pc;
} label_entry;

typedef struct {
    int opcode;
    int rd;
    int rs;
    int imm;
    const char *label;   /* points into g_source, or NULL for pure immediates */
    int line;
} insn_entry;

static label_entry g_labels[AS_MAX_LABELS];
static int g_label_count;

static insn_entry g_insns[AS_MAX_INSTRUCTIONS];
static int g_insn_count;

static char g_source[AS_MAX_SOURCE + 1];
static unsigned char g_bytes[AS_OUT_BYTES];

static void put_error(as_error *err, int line, int code)
{
    if (err != NULL) {
        err->line = line;
        err->code = code;
    }
}

static int is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static int is_alpha(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static int is_name_start(char c)
{
    return is_alpha(c) || c == '_';
}

static int is_name_char(char c)
{
    return is_alpha(c) || is_digit(c) || c == '_';
}

/* [A-Za-z_][A-Za-z0-9_]*, 1..15 characters. */
static int name_ok(const char *s)
{
    size_t n = strlen(s);
    size_t i;

    if (n == 0 || n > AS_MAX_NAME)
        return 0;
    if (!is_name_start(s[0]))
        return 0;
    for (i = 1; i < n; i++) {
        if (!is_name_char(s[i]))
            return 0;
    }
    return 1;
}

/* Trim leading/trailing spaces and tabs (and a stray trailing CR). */
static char *trim(char *s)
{
    size_t n;

    while (*s == ' ' || *s == '\t')
        s++;
    n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r'))
        s[--n] = '\0';
    return s;
}

static int mnemonic_code(const char *m)
{
    if (strcmp(m, "li") == 0)
        return 1;
    if (strcmp(m, "add") == 0)
        return 2;
    if (strcmp(m, "sub") == 0)
        return 3;
    if (strcmp(m, "and") == 0)
        return 4;
    if (strcmp(m, "or") == 0)
        return 5;
    if (strcmp(m, "ld") == 0)
        return 6;
    if (strcmp(m, "st") == 0)
        return 7;
    if (strcmp(m, "beqz") == 0)
        return 8;
    if (strcmp(m, "jmp") == 0)
        return 9;
    if (strcmp(m, "halt") == 0)
        return 10;
    return 0;
}

/* Returns 0..7 on success, -1 on a malformed register. */
static int parse_reg(const char *s)
{
    if (s[0] != 'r' || s[1] < '0' || s[1] > '7' || s[2] != '\0')
        return -1;
    return s[1] - '0';
}

/*
 * Parse a decimal immediate.
 * Returns 1 and stores the value on success, 0 when the value is out of the
 * 0..255 range, -1 when the token is not a decimal literal.
 */
static int parse_imm(const char *s, int *out)
{
    int negative = 0;
    long value = 0;

    if (*s == '-') {
        negative = 1;
        s++;
    }
    if (*s == '\0')
        return -1;
    while (*s != '\0') {
        if (!is_digit(*s))
            return -1;
        if (value < 1000000L) {
            value = value * 10 + (long)(*s - '0');
            if (value > 1000000L)
                value = 1000000L;
        }
        s++;
    }
    if (negative)
        value = -value;
    if (value < 0 || value > 255)
        return 0;
    *out = (int)value;
    return 1;
}

/*
 * Parse one source line (already isolated in the mutable g_source buffer).
 * Returns 0 on success or the negated AS_E* code on error.
 */
static int process_line(char *line, int lineno)
{
    size_t n = strlen(line);
    char *semi;
    char *s;
    size_t len;
    char *colon;
    int opcode;
    char *p;
    char *rest;
    char *tokens[2];
    int token_count;
    int expected;
    int rd = 0;
    int rs = 0;
    int imm = 0;
    const char *label = NULL;
    insn_entry *ins;

    /* Ignore one trailing CR (CRLF line endings). */
    if (n > 0 && line[n - 1] == '\r')
        line[n - 1] = '\0';

    semi = strchr(line, ';');
    if (semi != NULL)
        *semi = '\0';

    s = trim(line);
    if (*s == '\0')
        return 0;               /* blank line / full-line comment */

    len = strlen(s);
    colon = strchr(s, ':');
    if (colon != NULL) {
        size_t name_len;
        int i;

        /* A label line is exactly `name:`. */
        if (colon != s + len - 1)
            return -AS_EINVAL;
        *colon = '\0';
        if (!name_ok(s))
            return -AS_EINVAL;
        for (i = 0; i < g_label_count; i++) {
            if (strcmp(g_labels[i].name, s) == 0)
                return -AS_EDUPLABEL;
        }
        if (g_label_count >= AS_MAX_LABELS)
            return -AS_EBIG;
        name_len = strlen(s);
        memcpy(g_labels[g_label_count].name, s, name_len + 1);
        g_labels[g_label_count].pc = g_insn_count;
        g_label_count++;
        return 0;
    }

    /* Split mnemonic from the operand list. */
    p = s;
    while (*p != '\0' && *p != ' ' && *p != '\t')
        p++;
    if (*p != '\0') {
        *p = '\0';
        rest = p + 1;
    } else {
        rest = p;
    }

    opcode = mnemonic_code(s);
    if (opcode == 0)
        return -AS_EINVAL;

    switch (opcode) {
    case 9:                     /* jmp */
        expected = 1;
        break;
    case 10:                    /* halt */
        expected = 0;
        break;
    default:                    /* all remaining forms take 2 operands */
        expected = 2;
        break;
    }

    /* Split the operand list on commas; at most two operands exist. */
    token_count = 0;
    while (*rest == ' ' || *rest == '\t')
        rest++;
    if (*rest != '\0') {
        char *q = rest;
        for (;;) {
            char *comma = strchr(q, ',');
            char *tok;

            if (comma != NULL)
                *comma = '\0';
            tok = trim(q);
            if (*tok == '\0')
                return -AS_EINVAL;
            if (token_count >= 2)
                return -AS_EINVAL;
            tokens[token_count++] = tok;
            if (comma == NULL)
                break;
            q = comma + 1;
        }
    }
    if (token_count != expected)
        return -AS_EINVAL;

    switch (opcode) {
    case 1:                     /* li rd, imm */
        rd = parse_reg(tokens[0]);
        if (rd < 0)
            return -AS_EBADREG;
        {
            int r = parse_imm(tokens[1], &imm);
            if (r < 0)
                return -AS_EINVAL;
            if (r == 0)
                return -AS_ERANGE;
        }
        break;
    case 2:                     /* add rd, rs */
    case 3:                     /* sub rd, rs */
    case 4:                     /* and rd, rs */
    case 5:                     /* or  rd, rs */
        rd = parse_reg(tokens[0]);
        if (rd < 0)
            return -AS_EBADREG;
        rs = parse_reg(tokens[1]);
        if (rs < 0)
            return -AS_EBADREG;
        break;
    case 6:                     /* ld rd, imm */
    case 7:                     /* st rd, imm */
        rd = parse_reg(tokens[0]);
        if (rd < 0)
            return -AS_EBADREG;
        {
            int r = parse_imm(tokens[1], &imm);
            if (r < 0)
                return -AS_EINVAL;
            if (r == 0)
                return -AS_ERANGE;
        }
        break;
    case 8:                     /* beqz rd, label */
        rd = parse_reg(tokens[0]);
        if (rd < 0)
            return -AS_EBADREG;
        if (!name_ok(tokens[1]))
            return -AS_EINVAL;
        label = tokens[1];
        break;
    case 9:                     /* jmp label */
        if (!name_ok(tokens[0]))
            return -AS_EINVAL;
        label = tokens[0];
        break;
    default:                    /* halt */
        break;
    }

    if (g_insn_count >= AS_MAX_INSTRUCTIONS)
        return -AS_EBIG;

    ins = &g_insns[g_insn_count];
    ins->opcode = opcode;
    ins->rd = rd;
    ins->rs = rs;
    ins->imm = imm;
    ins->label = label;
    ins->line = lineno;
    g_insn_count++;
    return 0;
}

/* Second pass: resolve label operands and encode into g_bytes. */
static int encode_all(as_error *err)
{
    int i;

    for (i = 0; i < g_insn_count; i++) {
        const insn_entry *in = &g_insns[i];
        unsigned char b[4];

        b[0] = (unsigned char)in->opcode;
        b[1] = (unsigned char)in->rd;
        b[2] = (unsigned char)in->rs;
        b[3] = 0;
        if (in->label != NULL) {
            int target = -1;
            int offset;
            int j;

            for (j = 0; j < g_label_count; j++) {
                if (strcmp(g_labels[j].name, in->label) == 0) {
                    target = g_labels[j].pc;
                    break;
                }
            }
            if (target < 0) {
                put_error(err, in->line, AS_EUNDEF);
                return -AS_EUNDEF;
            }
            offset = target - (i + 1);
            if (offset < -128 || offset > 127) {
                put_error(err, in->line, AS_ERANGE);
                return -AS_ERANGE;
            }
            b[3] = (unsigned char)(offset & 0xff);
        } else {
            b[3] = (unsigned char)in->imm;
        }
        memcpy(&g_bytes[4 * i], b, 4);
    }
    return 0;
}

int as_assemble(const char *src, unsigned char *out, size_t cap, size_t *out_len,
                as_error *err)
{
    size_t n;
    size_t total;
    char *p;
    int lineno;

    if (out_len != NULL)
        *out_len = 0;
    if (src == NULL || out == NULL || out_len == NULL) {
        put_error(err, 0, AS_EINVAL);
        return -AS_EINVAL;
    }

    n = strlen(src);
    if (n > (size_t)AS_MAX_SOURCE) {
        put_error(err, 0, AS_EBIG);
        return -AS_EBIG;
    }
    memcpy(g_source, src, n + 1);

    g_label_count = 0;
    g_insn_count = 0;

    lineno = 1;
    p = g_source;
    while (*p != '\0') {
        char *nl = strchr(p, '\n');
        int rc;

        if (nl != NULL)
            *nl = '\0';
        rc = process_line(p, lineno);
        if (rc < 0) {
            put_error(err, lineno, -rc);
            return rc;
        }
        if (nl == NULL)
            break;
        p = nl + 1;
        lineno++;
    }

    total = (size_t)g_insn_count * 4;
    if (cap < total) {
        put_error(err, 0, AS_ENOSPC);
        return -AS_ENOSPC;
    }

    {
        int rc = encode_all(err);
        if (rc < 0)
            return rc;
    }

    if (total > 0)
        memcpy(out, g_bytes, total);
    *out_len = total;
    return 0;
}
