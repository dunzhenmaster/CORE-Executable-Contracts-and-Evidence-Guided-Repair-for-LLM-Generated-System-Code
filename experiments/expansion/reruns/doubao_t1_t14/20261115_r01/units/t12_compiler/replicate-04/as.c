#include "as.h"

#include <string.h>

/*
 * Tiny two-pass assembler.
 *
 * Pass 1: split the source into lines, strip comments/whitespace, validate
 *         every label and instruction syntactically, record labels with their
 *         instruction PC and keep a parsed record per instruction.
 * Pass 2: resolve branch/jmp labels to signed 8-bit offsets and emit the
 *         4-byte little-endian encoding [opcode, rd, rs, imm8].
 *
 * All storage is fixed-size (bounds come from as.h); no heap use or I/O.
 */

#define KIND_REG   0
#define KIND_IMM   1
#define KIND_LABEL 2
#define KIND_NONE  (-1)

typedef struct {
    int line;                       /* 1-based source line */
    int op;                         /* opcode byte */
    int rd;
    int rs;
    int imm;                        /* raw imm, or branch offset after pass 2 */
    int is_branch;                  /* nonzero for beqz/jmp */
    char label[16];                 /* branch target name (when is_branch) */
} rec_t;

typedef struct {
    char name[16];
    int pc;                         /* instruction index of the label */
} label_t;

struct opinfo {
    const char *mnemonic;
    int op;
    int nops;
    int kind0;
    int kind1;
};

static const struct opinfo k_ops[] = {
    { "li",   1, 2, KIND_REG,   KIND_IMM   },
    { "add",  2, 2, KIND_REG,   KIND_REG   },
    { "sub",  3, 2, KIND_REG,   KIND_REG   },
    { "and",  4, 2, KIND_REG,   KIND_REG   },
    { "or",   5, 2, KIND_REG,   KIND_REG   },
    { "ld",   6, 2, KIND_REG,   KIND_IMM   },
    { "st",   7, 2, KIND_REG,   KIND_IMM   },
    { "beqz", 8, 2, KIND_REG,   KIND_LABEL },
    { "jmp",  9, 1, KIND_LABEL, KIND_NONE  },
    { "halt", 10, 0, KIND_NONE, KIND_NONE  },
};

static int is_ws(char c)
{
    return c == ' ' || c == '\t';
}

static int is_id_start(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int is_id_char(char c)
{
    return is_id_start(c) || (c >= '0' && c <= '9');
}

/* [A-Za-z_][A-Za-z0-9_]*, 1..15 characters */
static int valid_name(const char *s)
{
    size_t n = strlen(s);
    size_t i;

    if (n < 1 || n > 15)
        return 0;
    if (!is_id_start(s[0]))
        return 0;
    for (i = 1; i < n; i++) {
        if (!is_id_char(s[i]))
            return 0;
    }
    return 1;
}

static char *trim(char *s)
{
    char *end;

    while (is_ws(*s))
        s++;
    end = s + strlen(s);
    while (end > s && is_ws(end[-1]))
        end--;
    *end = '\0';
    return s;
}

/* r0..r7, strictly two characters; returns register number or -1 */
static int parse_reg(const char *s)
{
    if (s[0] != 'r' || s[1] < '0' || s[1] > '7' || s[2] != '\0')
        return -1;
    return s[1] - '0';
}

/* decimal 0..255: 0 ok, -1 bad syntax, 1 out of range */
static int parse_imm(const char *s, int *out)
{
    int val = 0;

    if (*s == '\0')
        return -1;
    for (; *s != '\0'; s++) {
        if (*s < '0' || *s > '9')
            return -1;
        val = val * 10 + (*s - '0');
        if (val > 255)
            return 1;
    }
    *out = val;
    return 0;
}

static const struct opinfo *find_op(const char *mnemonic)
{
    size_t i;

    for (i = 0; i < sizeof(k_ops) / sizeof(k_ops[0]); i++) {
        if (strcmp(mnemonic, k_ops[i].mnemonic) == 0)
            return &k_ops[i];
    }
    return NULL;
}

static int fail(as_error *err, size_t *out_len, int line, int code)
{
    err->line = line;
    err->code = code;
    *out_len = 0;
    return -code;
}

int as_assemble(const char *src, unsigned char *out, size_t cap, size_t *out_len,
                as_error *err)
{
    char buf[AS_MAX_SOURCE + 1];
    rec_t recs[AS_MAX_INSTRUCTIONS];
    label_t labs[AS_MAX_LABELS];
    int ninstr = 0;
    int nlabels = 0;
    const char *p = src;
    int line = 1;

    *out_len = 0;

    if (strlen(src) > AS_MAX_SOURCE)
        return fail(err, out_len, 0, AS_EBIG);

    /* ---- pass 1: syntax, labels, parsed instruction records ---- */
    for (;;) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char *t;
        char *colon;

        memcpy(buf, p, len);
        buf[len] = '\0';

        /* drop a trailing CR, then any comment */
        if (len > 0 && buf[len - 1] == '\r')
            buf[len - 1] = '\0';
        {
            char *semi = strchr(buf, ';');
            if (semi != NULL)
                *semi = '\0';
        }
        t = trim(buf);

        if (*t != '\0') {
            colon = strchr(t, ':');
            if (colon != NULL) {
                /* label line: exactly `name:` and nothing else */
                char *name;
                int i;

                if (colon[1] != '\0')
                    return fail(err, out_len, line, AS_EINVAL);
                *colon = '\0';
                name = t;
                if (!valid_name(name))
                    return fail(err, out_len, line, AS_EINVAL);
                for (i = 0; i < nlabels; i++) {
                    if (strcmp(labs[i].name, name) == 0)
                        return fail(err, out_len, line, AS_EDUPLABEL);
                }
                if (nlabels >= AS_MAX_LABELS)
                    return fail(err, out_len, line, AS_EBIG);
                strcpy(labs[nlabels].name, name);
                labs[nlabels].pc = ninstr;
                nlabels++;
            } else {
                /* instruction line */
                char *q = t;
                const struct opinfo *info;
                char *tokens[4];
                int ntok = 0;
                char *cur;
                rec_t r;
                int i;

                while (*q != '\0' && !is_ws(*q))
                    q++;
                if (*q != '\0') {
                    *q = '\0';
                    q++;
                }
                while (is_ws(*q))
                    q++;

                info = find_op(t);
                if (info == NULL)
                    return fail(err, out_len, line, AS_EINVAL);

                /* split comma-separated operands (none when q is empty) */
                cur = q;
                while (*cur != '\0') {
                    char *comma = strchr(cur, ',');

                    if (ntok >= 4)
                        return fail(err, out_len, line, AS_EINVAL);
                    if (comma != NULL) {
                        *comma = '\0';
                        tokens[ntok++] = cur;
                        cur = comma + 1;
                    } else {
                        tokens[ntok++] = cur;
                        break;
                    }
                }
                for (i = 0; i < ntok; i++) {
                    tokens[i] = trim(tokens[i]);
                    if (*tokens[i] == '\0')
                        return fail(err, out_len, line, AS_EINVAL);
                }
                if (ntok != info->nops)
                    return fail(err, out_len, line, AS_EINVAL);

                r.line = line;
                r.op = info->op;
                r.rd = 0;
                r.rs = 0;
                r.imm = 0;
                r.is_branch = 0;
                r.label[0] = '\0';

                for (i = 0; i < info->nops; i++) {
                    int kind = (i == 0) ? info->kind0 : info->kind1;
                    const char *tok = tokens[i];

                    if (kind == KIND_REG) {
                        int reg = parse_reg(tok);

                        if (reg < 0)
                            return fail(err, out_len, line, AS_EBADREG);
                        if (i == 0)
                            r.rd = reg;
                        else
                            r.rs = reg;
                    } else if (kind == KIND_IMM) {
                        int val;
                        int st = parse_imm(tok, &val);

                        if (st < 0)
                            return fail(err, out_len, line, AS_EINVAL);
                        if (st > 0)
                            return fail(err, out_len, line, AS_ERANGE);
                        r.imm = val;
                    } else { /* KIND_LABEL */
                        if (!valid_name(tok))
                            return fail(err, out_len, line, AS_EINVAL);
                        strcpy(r.label, tok);
                        r.is_branch = 1;
                    }
                }

                if (ninstr >= AS_MAX_INSTRUCTIONS)
                    return fail(err, out_len, line, AS_EBIG);
                recs[ninstr++] = r;
            }
        }

        if (nl == NULL)
            break;
        p = nl + 1;
        line++;
    }

    /* output capacity is known only after pass 1 */
    if (cap < (size_t)ninstr * 4u)
        return fail(err, out_len, 0, AS_ENOSPC);

    /* ---- pass 2: resolve labels and emit bytes ---- */
    for (int i = 0; i < ninstr; i++) {
        int imm = recs[i].imm;

        if (recs[i].is_branch) {
            int target = -1;
            int offset;
            int j;

            for (j = 0; j < nlabels; j++) {
                if (strcmp(labs[j].name, recs[i].label) == 0) {
                    target = labs[j].pc;
                    break;
                }
            }
            if (target < 0)
                return fail(err, out_len, recs[i].line, AS_EUNDEF);

            offset = target - (i + 1);
            if (offset < -128 || offset > 127)
                return fail(err, out_len, recs[i].line, AS_ERANGE);
            imm = offset & 0xFF;
        }

        out[(size_t)i * 4 + 0] = (unsigned char)recs[i].op;
        out[(size_t)i * 4 + 1] = (unsigned char)recs[i].rd;
        out[(size_t)i * 4 + 2] = (unsigned char)recs[i].rs;
        out[(size_t)i * 4 + 3] = (unsigned char)imm;
    }

    *out_len = (size_t)ninstr * 4u;
    return 0;
}
