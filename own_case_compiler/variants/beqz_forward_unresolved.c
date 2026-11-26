#include "as.h"

#include <ctype.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    int op;
    int rd;
    int rs;
    int kind;      /* 0 none, 1 rd+imm, 2 rd+rs, 3 rd+label, 4 label */
    int imm;
    char label[16];
    int line;
} inst_t;

typedef struct {
    char name[16];
    int pc;
} label_t;

static const struct { const char *name; int op; int kind; } OPS[] = {
    {"li", 1, 1}, {"add", 2, 2}, {"sub", 3, 2}, {"and", 4, 2}, {"or", 5, 2},
    {"ld", 6, 1}, {"st", 7, 1}, {"beqz", 8, 3}, {"jmp", 9, 4}, {"halt", 10, 0},
};

static int set_err(as_error *err, int line, int code) {
    if (err != NULL) { err->line = line; err->code = code; }
    return -code;
}

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = '\0';
    return s;
}

static int valid_label(const char *s) {
    size_t n = strlen(s);
    if (n < 1 || n > 15) return 0;
    if (!(isalpha((unsigned char)s[0]) || s[0] == '_')) return 0;
    for (size_t i = 1; i < n; i++)
        if (!(isalnum((unsigned char)s[i]) || s[i] == '_')) return 0;
    return 1;
}

static int parse_reg(const char *s, int *reg) {
    size_t n = strlen(s);
    if (n != 2 || s[0] != 'r' || s[1] < '0' || s[1] > '9') return AS_EINVAL;
    if (s[1] > '7') return AS_EBADREG;
    *reg = s[1] - '0';
    return 0;
}

static int parse_imm(const char *s, int *imm) {
    if (*s == '\0') return AS_EINVAL;
    long v = 0;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9') return AS_EINVAL;
        v = v * 10 + (*p - '0');
        if (v > 255) return AS_ERANGE;
    }
    *imm = (int)v;
    return 0;
}

static int split_ops(char *s, char *parts[3], int *n) {
    *n = 0;
    if (*s == '\0') return 0;
    parts[(*n)++] = s;
    for (char *p = s; *p; p++) {
        if (*p == ',') {
            *p = '\0';
            if (*n >= 3) return AS_EINVAL;
            parts[(*n)++] = p + 1;
        }
    }
    for (int i = 0; i < *n; i++) parts[i] = trim(parts[i]);
    return 0;
}

int as_assemble(const char *src, unsigned char *out, size_t cap, size_t *out_len,
                as_error *err) {
    inst_t inst[AS_MAX_INSTRUCTIONS];
    label_t labels[AS_MAX_LABELS];
    int nic = 0, nlab = 0;
    char linebuf[160];

    if (err) { err->line = 0; err->code = 0; }
    if (src == NULL || out == NULL || out_len == NULL) return set_err(err, 0, AS_EINVAL);
    *out_len = 0;
    if (strlen(src) > AS_MAX_SOURCE) return set_err(err, 0, AS_EBIG);

    int lineno = 0;
    const char *p = src;
    while (*p) {
        lineno++;
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len >= sizeof linebuf) return set_err(err, lineno, AS_EINVAL);
        memcpy(linebuf, p, len);
        linebuf[len] = '\0';
        if (len > 0 && linebuf[len - 1] == '\r') linebuf[len - 1] = '\0';
        char *semi = strchr(linebuf, ';');
        if (semi) *semi = '\0';
        char *line = trim(linebuf);
        if (*line == '\0') { p = nl ? nl + 1 : p + len; continue; }

        char *colon = strchr(line, ':');
        if (colon != NULL) {
            *colon = '\0';
            char *name = trim(line);
            char *rest = trim(colon + 1);
            if (*rest != '\0' || !valid_label(name)) return set_err(err, lineno, AS_EINVAL);
            if (nlab >= AS_MAX_LABELS) return set_err(err, lineno, AS_ENOSPC);
            for (int i = 0; i < nlab; i++)
                if (strcmp(labels[i].name, name) == 0) return set_err(err, lineno, AS_EDUPLABEL);
            strcpy(labels[nlab].name, name);
            labels[nlab].pc = nic;
            nlab++;
        } else {
            char *sp = line;
            while (*sp && *sp != ' ' && *sp != '\t') sp++;
            char save = *sp;
            *sp = '\0';
            const char *mn = line;
            int op = -1, kind = -1;
            for (size_t i = 0; i < sizeof OPS / sizeof OPS[0]; i++)
                if (strcmp(OPS[i].name, mn) == 0) { op = OPS[i].op; kind = OPS[i].kind; break; }
            *sp = save;
            if (op < 0) return set_err(err, lineno, AS_EINVAL);
            if (nic >= AS_MAX_INSTRUCTIONS) return set_err(err, lineno, AS_ENOSPC);

            char *rest = trim(sp);
            char *parts[3];
            int np = 0;
            int rc = split_ops(rest, parts, &np);
            if (rc) return set_err(err, lineno, rc);

            inst_t *in = &inst[nic];
            memset(in, 0, sizeof *in);
            in->op = op; in->kind = kind; in->rd = 0; in->rs = 0; in->imm = 0;
            in->line = lineno;
            int need = (kind == 0) ? 0 : (kind == 4 ? 1 : 2);
            if (np != need) return set_err(err, lineno, AS_EINVAL);
            if (kind == 0) {
                /* halt */
            } else if (kind == 1) {
                rc = parse_reg(parts[0], &in->rd); if (rc) return set_err(err, lineno, rc);
                rc = parse_imm(parts[1], &in->imm); if (rc) return set_err(err, lineno, rc);
            } else if (kind == 2) {
                rc = parse_reg(parts[0], &in->rd); if (rc) return set_err(err, lineno, rc);
                rc = parse_reg(parts[1], &in->rs); if (rc) return set_err(err, lineno, rc);
            } else if (kind == 3) {
                rc = parse_reg(parts[0], &in->rd); if (rc) return set_err(err, lineno, rc);
                if (!valid_label(parts[1])) return set_err(err, lineno, AS_EINVAL);
                strcpy(in->label, parts[1]);
            } else {
                if (!valid_label(parts[0])) return set_err(err, lineno, AS_EINVAL);
                strcpy(in->label, parts[0]);
            }
            nic++;
        }
        p = nl ? nl + 1 : p + len;
    }

    unsigned char tmp[AS_OUT_BYTES];
    for (int i = 0; i < nic; i++) {
        int imm = inst[i].imm;
        if (inst[i].kind == 3 || inst[i].kind == 4) {
            int target = -1;
            for (int j = 0; j < nlab; j++)
                if ((inst[i].op != 8 || labels[j].pc <= i) && strcmp(labels[j].name, inst[i].label) == 0) { target = labels[j].pc; break; }
            if (target < 0) return set_err(err, inst[i].line, AS_EUNDEF);
            int off = target - (i + 1);
            if (off < -128 || off > 127) return set_err(err, inst[i].line, AS_ERANGE);
            imm = off & 0xFF;
        }
        tmp[4 * i] = (unsigned char)inst[i].op;
        tmp[4 * i + 1] = (unsigned char)inst[i].rd;
        tmp[4 * i + 2] = (unsigned char)inst[i].rs;
        tmp[4 * i + 3] = (unsigned char)imm;
    }
    if ((size_t)nic * 4 > cap) return set_err(err, 0, AS_ENOSPC);
    memcpy(out, tmp, (size_t)nic * 4);
    *out_len = (size_t)nic * 4;
    return 0;
}
