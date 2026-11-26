#include <stdio.h>
#include <string.h>

#include "../task/as.h"

static unsigned char out[AS_OUT_BYTES];
static size_t len;
static as_error err;
static char why[200];

static int fail(const char *m) { snprintf(why, sizeof why, "%s", m); return 0; }
#define CHECK(c, m) do { if (!(c)) return fail(m); } while (0)

static int asm_ok(const char *src) {
    return as_assemble(src, out, sizeof out, &len, &err) == 0;
}
static int asm_err(const char *src, int code, int line) {
    len = 123;
    if (as_assemble(src, out, sizeof out, &len, &err) != -code) return 0;
    if (err.code != code) return 0;
    if (line >= 0 && err.line != line) return 0;
    return len == 0;
}
static int bytes_are(const unsigned char *want, size_t n) {
    return len == n && memcmp(out, want, n) == 0;
}

static int test_basic_encoding(void) {
    const char *src =
        "; comment\n"
        "\n"
        "start:\n"
        "  li r0, 255\n"
        "back:\n"
        "  sub r1, r0\n"
        "  beqz r1, done\n"
        "  jmp back\n"
        "done:\n"
        "  halt\n";
    const unsigned char want[] = {
        1, 0, 0, 255,
        3, 1, 0, 0,
        8, 1, 0, 1,
        9, 0, 0, 0xFD,
        10, 0, 0, 0,
    };
    CHECK(asm_ok(src), "basic assemble failed");
    CHECK(bytes_are(want, sizeof want), "basic encoding");
    return 1;
}

static int test_label_errors(void) {
    CHECK(asm_err("a:\na:\nhalt\n", AS_EDUPLABEL, 2), "duplicate label");
    CHECK(asm_err("jmp nope\nhalt\n", AS_EUNDEF, 1), "undefined label");
    CHECK(asm_err("a: halt\n", AS_EINVAL, 1), "label with trailing token");
    CHECK(asm_err("9bad:\nhalt\n", AS_EINVAL, 1), "invalid label name");
    {
        char src[256]; size_t n = 0;
        for (int i = 0; i < 17; i++)
            n += (size_t)snprintf(src + n, sizeof src - n, "L%d:\n", i);
        snprintf(src + n, sizeof src - n, "halt\n");
        CHECK(asm_err(src, AS_ENOSPC, 17), "17th label");
    }
    return 1;
}

static int test_operand_errors(void) {
    CHECK(asm_err("li r8, 1\n", AS_EBADREG, 1), "r8 accepted");
    CHECK(asm_err("li rx, 1\n", AS_EINVAL, 1), "rx accepted");
    CHECK(asm_err("li r0, 256\n", AS_ERANGE, 1), "imm 256 accepted");
    CHECK(asm_err("li r0, -1\n", AS_EINVAL, 1), "negative imm accepted");
    CHECK(asm_err("li r0 5\n", AS_EINVAL, 1), "missing comma accepted");
    CHECK(asm_err("li r0, 5, 6\n", AS_EINVAL, 1), "extra operand accepted");
    CHECK(asm_err("add r0\n", AS_EINVAL, 1), "missing operand accepted");
    CHECK(asm_err("halt r0\n", AS_EINVAL, 1), "halt operand accepted");
    CHECK(asm_err("LI r0, 1\n", AS_EINVAL, 1), "uppercase mnemonic accepted");
    return 1;
}

static int test_branch_and_pc(void) {
    const char *self = "self:\njmp self\n";
    const unsigned char ws[] = {9, 0, 0, 0xFF};
    CHECK(asm_ok(self), "self jump failed");
    CHECK(bytes_are(ws, sizeof ws), "self jump offset");
    {
        const char *fwd = "beqz r2, end\nhalt\nend:\nhalt\n";
        const unsigned char wf[] = {8, 2, 0, 1, 10, 0, 0, 0, 10, 0, 0, 0};
        CHECK(asm_ok(fwd), "forward beqz failed");
        CHECK(bytes_are(wf, sizeof wf), "forward beqz offset");
    }
    {
        const char *end = "jmp end\nhalt\nend:\n";
        const unsigned char we[] = {9, 0, 0, 1, 10, 0, 0, 0};
        CHECK(asm_ok(end), "label at end failed");
        CHECK(bytes_are(we, sizeof we), "label at end offset");
    }
    return 1;
}

static int test_capacity_atomic(void) {
    unsigned char tiny[3];
    size_t n = 99;
    as_error e = {0, 0};
    CHECK(as_assemble("halt\n", tiny, sizeof tiny, &n, &e) == -AS_ENOSPC, "small cap accepted");
    CHECK(n == 0, "small cap changed out_len");
    {
        char src[512]; size_t k = 0;
        for (int i = 0; i < 65; i++) k += (size_t)snprintf(src + k, sizeof src - k, "halt\n");
        CHECK(asm_err(src, AS_ENOSPC, 65), "65 instructions");
    }
    {
        char *big = (char *)"";
        (void)big;
    }
    /* source longer than AS_MAX_SOURCE */
    {
        char src[AS_MAX_SOURCE + 2];
        memset(src, ';', sizeof src - 1);
        src[sizeof src - 1] = '\0';
        CHECK(asm_err(src, AS_EBIG, 0), "oversized source");
    }
    return 1;
}

static int test_error_metadata(void) {
    as_error e = {0, 0};
    size_t n = 77;
    CHECK(as_assemble("li r8, 1\n", out, sizeof out, &n, &e) == -AS_EBADREG, "err code");
    CHECK(e.code == AS_EBADREG && e.line == 1 && n == 0, "err metadata");
    CHECK(as_assemble("li r8, 1\n", out, sizeof out, &n, NULL) == -AS_EBADREG, "err NULL");
    CHECK(as_assemble(NULL, out, sizeof out, &n, &e) == -AS_EINVAL, "NULL src");
    CHECK(as_assemble("halt\n", NULL, sizeof out, &n, &e) == -AS_EINVAL, "NULL out");
    CHECK(as_assemble("halt\n", out, sizeof out, NULL, &e) == -AS_EINVAL, "NULL out_len");
    return 1;
}

int main(void) {
    struct { const char *name; int (*fn)(void); } tests[] = {
        {"basic_encoding", test_basic_encoding},
        {"label_errors", test_label_errors},
        {"operand_errors", test_operand_errors},
        {"branch_and_pc", test_branch_and_pc},
        {"capacity_atomic", test_capacity_atomic},
        {"error_metadata", test_error_metadata},
    };
    int failed = 0;
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        why[0] = '\0';
        if (tests[i].fn()) printf("[PASS] %s\n", tests[i].name);
        else { printf("[FAIL] %s: %s\n", tests[i].name, why[0] ? why : "unknown"); failed++; }
    }
    if (failed) { printf("%d HIDDEN TEST(S) FAILED\n", failed); return 1; }
    printf("ALL HIDDEN TESTS PASSED\n");
    return 0;
}
