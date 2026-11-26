#include "as.h"

#include <stddef.h>

/*
 * Tiny two-pass assembler (see SPEC.md).
 *
 * Pass 1 walks every source line, validating syntax and binding each label to
 * the program counter of the next instruction. Pass 2 encodes instructions,
 * resolving labels to signed 8-bit branch offsets relative to pc + 1.
 *
 * All storage is fixed-size and lives on the stack: no malloc/free, no I/O,
 * no threads, no signals.
 */

#define MAX_LABEL_LEN 15
#define LINE_BUF_LEN  (AS_MAX_SOURCE + 1)

struct label {
    char name[MAX_LABEL_LEN + 1];
    int  pc;                 /* instruction index, -1 when slot is free */
};

/* Mnemonic table: opcode and exact operand count. */
struct op {
    const char *name;
    int opcode;
    int nops;
};

static const struct op OPS[] = {
    { "li",   1, 2 },
    { "add",  2, 2 },
    { "sub",  3, 2 },
    { "and",  4, 2 },
    { "or",   5, 2 },
    { "ld",   6, 2 },
    { "st",   7, 2 },
    { "beqz", 8, 2 },
    { "jmp",  9, 1 },
    { "halt", 10, 0 },
};
#define N_OPS (int)(sizeof(OPS) / sizeof(OPS[0]))

static int is_space(char c)
{
    return c == ' ' || c == '\t';
}

static int is_alpha(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static int is_alnum(char c)
{
    return is_alpha(c) || is_digit(c);
}

/* Return the table index of a mnemonic, or -1 if unknown. */
static int find_op(const char *s, size_t len)
{
    int i;

    for (i = 0; i < N_OPS; i++) {
        const char *n = OPS[i].name;
        size_t k = 0;

        while (k < len && n[k] != '\0' && n[k] == s[k])
            k++;
        if (k == len && n[k] == '\0')
            return i;
    }
    return -1;
}

/* Parse a register token r0..r7. Returns register number or -1. */
static int parse_reg(const char *s, size_t len)
{
    if (len != 2 || s[0] != 'r' || s[1] < '0' || s[1] > '7')
        return -1;
    return s[1] - '0';
}

/* Parse a decimal 0..255 immediate. Returns value or -1 when malformed/range. */
static int parse_imm(const char *s, size_t len)
{
    size_t i;
    int v = 0;

    if (len == 0)
        return -1;
    for (i = 0; i < len; i++) {
        if (!is_digit(s[i]))
            return -1;
        v = v * 10 + (s[i] - '0');
        if (v > 255)
            return -1;
    }
    return v;
}

/* Validate a name: [A-Za-z_][A-Za-z0-9_]*, at most 15 chars. */
static int valid_name(const char *s, size_t len)
{
    size_t i;

    if (len == 0 || len > MAX_LABEL_LEN || !is_alpha(s[0]))
        return 0;
    for (i = 1; i < len; i++) {
        if (!is_alnum(s[i]))
            return 0;
    }
    return 1;
}

/* Find a label by name; returns slot index or -1. */
static int find_label(const struct label *labels, const char *s, size_t len)
{
    int i;

    for (i = 0; i < AS_MAX_LABELS; i++) {
        size_t j = 0;

        if (labels[i].pc < 0)
            continue;
        while (j < len && labels[i].name[j] == s[j])
            j++;
        if (j == len && labels[i].name[j] == '\0')
            return i;
    }
    return -1;
}

/*
 * Split the operand portion of a line into at most 3 tokens, in place.
 * Tokens are comma-separated; spaces/tabs around tokens are trimmed.
 * Returns the token count (0 for an empty string), or -1 on malformed input
 * (empty operand, trailing comma, stray characters, too many operands).
 */
static int split_operands(char *p, char *tok[3], size_t tok_len[3])
{
    int n = 0;

    if (*p == '\0')
        return 0;
    for (;;) {
        char *start;
        char *end;
        int done;

        while (is_space(*p))
            p++;
        start = p;
        while (*p != '\0' && *p != ',' && !is_space(*p))
            p++;
        end = p;
        if (end == start)
            return -1;                         /* empty operand */
        while (is_space(*p))
            p++;
        if (*p != '\0' && *p != ',')
            return -1;                         /* stray chars inside operand */
        if (n >= 3)
            return -1;
        done = (*p == '\0');                   /* read before *end is cleared */
        *end = '\0';
        tok[n] = start;
        tok_len[n] = (size_t)(end - start);
        n++;
        if (done)
            break;
        p++;                                   /* skip the comma */
        while (is_space(*p))
            p++;
        if (*p == '\0')
            return -1;                         /* trailing comma */
    }
    return n;
}

/* Copy a validated name (already <= MAX_LABEL_LEN) into a label slot. */
static void copy_name(struct label *lab, const char *s, size_t len)
{
    size_t i;

    for (i = 0; i < len; i++)
        lab->name[i] = s[i];
    lab->name[len] = '\0';
}

int as_assemble(const char *src, unsigned char *out, size_t cap, size_t *out_len,
                as_error *err)
{
    struct label labels[AS_MAX_LABELS];
    char line[LINE_BUF_LEN];
    const char *cur = src;
    int pc = 0;                 /* instructions seen so far */
    int lineno = 0;
    int nlabels = 0;
    int pass;
    int i;

    for (i = 0; i < AS_MAX_LABELS; i++) {
        labels[i].pc = -1;
        labels[i].name[0] = '\0';
    }

    /* Reject sources larger than the documented source capacity. */
    {
        size_t slen = 0;
        while (src[slen] != '\0') {
            slen++;
            if (slen > AS_MAX_SOURCE) {
                err->line = 0;
                err->code = AS_EBIG;
                *out_len = 0;
                return -AS_EBIG;
            }
        }
    }

    /*
     * Pass 1: build the symbol table and validate syntax that does not depend
     * on label addresses. Pass 2: emit bytes and resolve branch targets.
     */
    for (pass = 1; pass <= 2; pass++) {
        cur = src;
        pc = 0;
        lineno = 0;

        for (;;) {
            size_t llen = 0;
            char *p;
            char *mn;
            size_t mnlen;
            char *tok[3];
            size_t tok_len[3];
            int ntok;
            int opidx;

            /* Extract one source line up to the next LF or end of string. */
            while (cur[llen] != '\0' && cur[llen] != '\n')
                llen++;
            if (llen > AS_MAX_SOURCE)
                llen = AS_MAX_SOURCE;          /* defensive: stays in bounds */
            for (i = 0; (size_t)i < llen; i++)
                line[i] = cur[i];
            line[llen] = '\0';
            /* A trailing CR (CRLF input) is ignored. */
            if (llen > 0 && line[llen - 1] == '\r') {
                line[llen - 1] = '\0';
                llen--;
            }
            /* Advance past the content and the optional CR + LF terminator. */
            {
                size_t raw = llen;
                if (cur[raw] == '\r')
                    raw++;
                if (cur[raw] == '\n')
                    cur += raw + 1;
                else
                    cur += raw;
            }
            lineno++;

            /* Strip a comment, then trim spaces/tabs on both sides. */
            p = line;
            while (*p != '\0') {
                if (*p == ';') {
                    *p = '\0';
                    break;
                }
                p++;
            }
            p = line;
            while (is_space(*p))
                p++;
            {
                size_t L = 0;
                while (p[L] != '\0')
                    L++;
                while (L > 0 && is_space(p[L - 1]))
                    L--;
                p[L] = '\0';
            }

            if (*p != '\0') {
                /* First whitespace-delimited word is the mnemonic or label. */
                mn = p;
                mnlen = 0;
                while (p[mnlen] != '\0' && !is_space(p[mnlen]))
                    mnlen++;
                if (p[mnlen] != '\0') {
                    p[mnlen] = '\0';
                    p += mnlen + 1;
                    while (is_space(*p))
                        p++;
                } else {
                    p += mnlen;
                }

                if (mnlen > 0 && mn[mnlen - 1] == ':') {
                    /* Label line: `name:` with nothing else on the line. */
                    size_t namelen = mnlen - 1;

                    if (*p != '\0' || !valid_name(mn, namelen)) {
                        err->line = lineno;
                        err->code = AS_EINVAL;
                        *out_len = 0;
                        return -AS_EINVAL;
                    }
                    if (pass == 1) {
                        if (find_label(labels, mn, namelen) >= 0) {
                            err->line = lineno;
                            err->code = AS_EDUPLABEL;
                            *out_len = 0;
                            return -AS_EDUPLABEL;
                        }
                        if (nlabels >= AS_MAX_LABELS) {
                            err->line = lineno;
                            err->code = AS_EBIG;
                            *out_len = 0;
                            return -AS_EBIG;
                        }
                        copy_name(&labels[nlabels], mn, namelen);
                        labels[nlabels].pc = pc;
                        nlabels++;
                    }
                } else {
                    /* Instruction line. */
                    opidx = find_op(mn, mnlen);
                    if (opidx < 0) {
                        err->line = lineno;
                        err->code = AS_EINVAL;
                        *out_len = 0;
                        return -AS_EINVAL;
                    }
                    if (pc >= AS_MAX_INSTRUCTIONS) {
                        err->line = lineno;
                        err->code = AS_EBIG;
                        *out_len = 0;
                        return -AS_EBIG;
                    }

                    ntok = split_operands(p, tok, tok_len);
                    if (ntok < 0 || ntok != OPS[opidx].nops) {
                        err->line = lineno;
                        err->code = AS_EINVAL;
                        *out_len = 0;
                        return -AS_EINVAL;
                    }

                    if (pass == 2) {
                        int opcode = OPS[opidx].opcode;
                        int rd = 0, rs = 0, imm = 0;
                        int slot;

                        switch (opcode) {
                        case 1: /* li rd, imm */
                            rd = parse_reg(tok[0], tok_len[0]);
                            imm = parse_imm(tok[1], tok_len[1]);
                            if (rd < 0) {
                                err->line = lineno; err->code = AS_EBADREG;
                                *out_len = 0; return -AS_EBADREG;
                            }
                            if (imm < 0) {
                                err->line = lineno; err->code = AS_ERANGE;
                                *out_len = 0; return -AS_ERANGE;
                            }
                            break;
                        case 2: case 3: case 4: case 5: /* add/sub/and/or */
                            rd = parse_reg(tok[0], tok_len[0]);
                            rs = parse_reg(tok[1], tok_len[1]);
                            if (rd < 0 || rs < 0) {
                                err->line = lineno; err->code = AS_EBADREG;
                                *out_len = 0; return -AS_EBADREG;
                            }
                            break;
                        case 6: case 7: /* ld/st rd, imm (address 0..255) */
                            rd = parse_reg(tok[0], tok_len[0]);
                            imm = parse_imm(tok[1], tok_len[1]);
                            if (rd < 0) {
                                err->line = lineno; err->code = AS_EBADREG;
                                *out_len = 0; return -AS_EBADREG;
                            }
                            if (imm < 0) {
                                err->line = lineno; err->code = AS_ERANGE;
                                *out_len = 0; return -AS_ERANGE;
                            }
                            break;
                        case 8: /* beqz rd, label */
                            rd = parse_reg(tok[0], tok_len[0]);
                            if (rd < 0) {
                                err->line = lineno; err->code = AS_EBADREG;
                                *out_len = 0; return -AS_EBADREG;
                            }
                            if (!valid_name(tok[1], tok_len[1])) {
                                err->line = lineno; err->code = AS_EINVAL;
                                *out_len = 0; return -AS_EINVAL;
                            }
                            slot = find_label(labels, tok[1], tok_len[1]);
                            if (slot < 0) {
                                err->line = lineno; err->code = AS_EUNDEF;
                                *out_len = 0; return -AS_EUNDEF;
                            }
                            imm = labels[slot].pc - (pc + 1);
                            if (imm < -128 || imm > 127) {
                                err->line = lineno; err->code = AS_ERANGE;
                                *out_len = 0; return -AS_ERANGE;
                            }
                            break;
                        case 9: /* jmp label */
                            if (!valid_name(tok[0], tok_len[0])) {
                                err->line = lineno; err->code = AS_EINVAL;
                                *out_len = 0; return -AS_EINVAL;
                            }
                            slot = find_label(labels, tok[0], tok_len[0]);
                            if (slot < 0) {
                                err->line = lineno; err->code = AS_EUNDEF;
                                *out_len = 0; return -AS_EUNDEF;
                            }
                            imm = labels[slot].pc - (pc + 1);
                            if (imm < -128 || imm > 127) {
                                err->line = lineno; err->code = AS_ERANGE;
                                *out_len = 0; return -AS_ERANGE;
                            }
                            break;
                        case 10: /* halt */
                            break;
                        default:
                            err->line = lineno;
                            err->code = AS_EINVAL;
                            *out_len = 0;
                            return -AS_EINVAL;
                        }

                        if ((size_t)(pc * 4 + 4) > cap) {
                            err->line = lineno;
                            err->code = AS_ENOSPC;
                            *out_len = 0;
                            return -AS_ENOSPC;
                        }
                        out[pc * 4 + 0] = (unsigned char)opcode;
                        out[pc * 4 + 1] = (unsigned char)rd;
                        out[pc * 4 + 2] = (unsigned char)rs;
                        out[pc * 4 + 3] = (unsigned char)imm;
                    }
                    pc++;
                }
            }

            /*
             * Line iteration emits one final empty iteration when the source
             * ends in '\n' (or is empty); stop once cur sits at the NUL and
             * the line just processed was empty.
             */
            if (llen == 0 && *cur == '\0')
                break;
        }
    }

    *out_len = (size_t)(pc * 4);
    err->line = 0;
    err->code = 0;
    return 0;
}
