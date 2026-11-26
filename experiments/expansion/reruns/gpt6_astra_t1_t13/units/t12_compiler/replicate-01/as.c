#include "as.h"
#include <string.h>

struct label_record {
    char name[16];
    int pc;
};

struct instruction_record {
    unsigned char bytes[4];
    char target[16];
    int has_target;
    int line;
};

static int fail(as_error *err, int line, int code)
{
    if (err != NULL) {
        err->line = line;
        err->code = code;
    }
    return -code;
}

static int horizontal_space(char c)
{
    return c == ' ' || c == '\t';
}

static char *trim(char *s)
{
    char *end;
    while (horizontal_space(*s))
        ++s;
    end = s + strlen(s);
    while (end > s && horizontal_space(end[-1]))
        --end;
    *end = '\0';
    return s;
}

static int name_start(unsigned char c)
{
    return (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z') || c == '_';
}

static int valid_name(const char *s)
{
    size_t n = strlen(s);
    size_t i;
    if (n == 0 || n > 15 || !name_start((unsigned char)s[0]))
        return 0;
    for (i = 1; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!name_start(c) && !(c >= '0' && c <= '9'))
            return 0;
    }
    return 1;
}

static int parse_register(const char *s, unsigned char *value)
{
    if (strlen(s) != 2 || s[0] != 'r' || s[1] < '0' || s[1] > '7')
        return AS_EBADREG;
    *value = (unsigned char)(s[1] - '0');
    return 0;
}

static int parse_immediate(const char *s, unsigned char *value)
{
    unsigned int n = 0;
    int negative = 0;
    int too_large = 0;
    if (*s == '+' || *s == '-') {
        negative = *s == '-';
        ++s;
    }
    if (*s == '\0')
        return AS_EINVAL;
    for (; *s != '\0'; ++s) {
        if (*s < '0' || *s > '9')
            return AS_EINVAL;
        if (!too_large) {
            n = n * 10u + (unsigned int)(*s - '0');
            if (n > 255u)
                too_large = 1;
        }
    }
    if (too_large || (negative && n != 0))
        return AS_ERANGE;
    *value = (unsigned char)n;
    return 0;
}

static int parse_instruction(char *line, struct instruction_record *inst)
{
    static const struct {
        const char *name;
        unsigned char opcode;
        int form;
    } ops[] = {
        {"li",   1, 1},
        {"add",  2, 2},
        {"sub",  3, 2},
        {"and",  4, 2},
        {"or",   5, 2},
        {"ld",   6, 1},
        {"st",   7, 1},
        {"beqz", 8, 3},
        {"jmp",  9, 4},
        {"halt", 10, 0}
    };
    size_t i;
    char *args = line;
    char *comma;
    char *first;
    char *second;
    int code;
    while (*args != '\0' && !horizontal_space(*args))
        ++args;
    if (*args != '\0') {
        *args++ = '\0';
        args = trim(args);
    }
    for (i = 0; i < sizeof ops / sizeof ops[0]; ++i) {
        if (strcmp(line, ops[i].name) == 0)
            break;
    }
    if (i == sizeof ops / sizeof ops[0])
        return AS_EINVAL;
    memset(inst, 0, sizeof *inst);
    inst->bytes[0] = ops[i].opcode;
    if (ops[i].form == 0)
        return *args == '\0' ? 0 : AS_EINVAL;
    if (ops[i].form == 4) {
        if (!valid_name(args))
            return AS_EINVAL;
        strcpy(inst->target, args);
        inst->has_target = 1;
        return 0;
    }
    comma = strchr(args, ',');
    if (comma == NULL || strchr(comma + 1, ',') != NULL)
        return AS_EINVAL;
    *comma = '\0';
    first = trim(args);
    second = trim(comma + 1);
    if (*first == '\0' || *second == '\0')
        return AS_EINVAL;
    code = parse_register(first, &inst->bytes[1]);
    if (code != 0)
        return code;
    if (ops[i].form == 1)
        return parse_immediate(second, &inst->bytes[3]);
    if (ops[i].form == 2)
        return parse_register(second, &inst->bytes[2]);
    if (!valid_name(second))
        return AS_EINVAL;
    strcpy(inst->target, second);
    inst->has_target = 1;
    return 0;
}

int as_assemble(const char *src, unsigned char *out, size_t cap,
                size_t *out_len, as_error *err)
{
    char source[AS_MAX_SOURCE + 1];
    struct label_record labels[AS_MAX_LABELS];
    struct instruction_record instructions[AS_MAX_INSTRUCTIONS];
    size_t source_len = 0;
    size_t label_count = 0;
    size_t instruction_count = 0;
    size_t i;
    char *cursor;
    int line_number = 1;

    if (out_len != NULL)
        *out_len = 0;
    if (err != NULL) {
        err->line = 0;
        err->code = 0;
    }
    if (src == NULL || out == NULL || out_len == NULL)
        return fail(err, 0, AS_EINVAL);
    while (source_len <= AS_MAX_SOURCE && src[source_len] != '\0')
        ++source_len;
    if (source_len > AS_MAX_SOURCE)
        return fail(err, 0, AS_EBIG);
    memcpy(source, src, source_len + 1);
    cursor = source;

    for (;;) {
        char *next = strchr(cursor, '\n');
        char *line;
        char *comment;
        char *colon;
        size_t line_length;
        if (next != NULL)
            *next = '\0';
        line = trim(cursor);
        line_length = strlen(line);
        if (line_length != 0 && line[line_length - 1] == '\r')
            line[line_length - 1] = '\0';
        comment = strchr(line, ';');
        if (comment != NULL)
            *comment = '\0';
        line = trim(line);
        if (*line != '\0') {
            colon = strchr(line, ':');
            if (colon != NULL) {
                if (colon[1] != '\0')
                    return fail(err, line_number, AS_EINVAL);
                *colon = '\0';
                if (!valid_name(line))
                    return fail(err, line_number, AS_EINVAL);
                for (i = 0; i < label_count; ++i) {
                    if (strcmp(labels[i].name, line) == 0)
                        return fail(err, line_number, AS_EDUPLABEL);
                }
                if (label_count == AS_MAX_LABELS)
                    return fail(err, line_number, AS_EBIG);
                strcpy(labels[label_count].name, line);
                labels[label_count].pc = (int)instruction_count;
                ++label_count;
            } else {
                int code;
                if (instruction_count == AS_MAX_INSTRUCTIONS)
                    return fail(err, line_number, AS_EBIG);
                code = parse_instruction(line, &instructions[instruction_count]);
                if (code != 0)
                    return fail(err, line_number, code);
                instructions[instruction_count].line = line_number;
                ++instruction_count;
            }
        }
        if (next == NULL)
            break;
        cursor = next + 1;
        ++line_number;
    }

    for (i = 0; i < instruction_count; ++i) {
        if (instructions[i].has_target) {
            size_t j;
            int offset;
            for (j = 0; j < label_count; ++j) {
                if (strcmp(labels[j].name, instructions[i].target) == 0)
                    break;
            }
            if (j == label_count)
                return fail(err, instructions[i].line, AS_EUNDEF);
            offset = labels[j].pc - ((int)i + 1);
            if (offset < -128 || offset > 127)
                return fail(err, instructions[i].line, AS_ERANGE);
            instructions[i].bytes[3] = (unsigned char)offset;
        }
    }
    if (cap < instruction_count * 4)
        return fail(err, 0, AS_ENOSPC);
    for (i = 0; i < instruction_count; ++i)
        memcpy(out + i * 4, instructions[i].bytes, 4);
    *out_len = instruction_count * 4;
    return 0;
}
