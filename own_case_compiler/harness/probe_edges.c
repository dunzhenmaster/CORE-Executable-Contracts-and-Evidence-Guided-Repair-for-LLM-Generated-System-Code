#include <stdio.h>
#include <string.h>

#include "../task/as.h"

static unsigned char out[AS_OUT_BYTES];
static size_t len;
static as_error err;
static int failures, checks;
static void check(const char *n, int c) { checks++; printf("%s %s\n", c ? "PASS" : "FAIL", n); if (!c) failures++; }
static int ok(const char *s) { return as_assemble(s, out, sizeof out, &len, &err) == 0; }
static int er(const char *s, int code) { len = 9; return as_assemble(s, out, sizeof out, &len, &err) == -code && len == 0; }
static int bytes(const unsigned char *w, size_t n) { return len == n && memcmp(out, w, n) == 0; }

int main(void) {
    const unsigned char w1[] = {1, 0, 0, 255, 3, 1, 0, 0, 8, 1, 0, 1, 9, 0, 0, 0xFD, 10, 0, 0, 0};
    const char *src1 = "; c\n\nstart:\n li r0, 255\nback:\n sub r1, r0\n beqz r1, done\n jmp back\ndone:\n halt\n";
    check("basic", ok(src1) && bytes(w1, sizeof w1));
    check("empty", ok("") && len == 0);
    check("comments_only", ok("; a\n\n ; b\n") && len == 0);
    check("crlf", ok("halt\r\n") && bytes((const unsigned char[]){10,0,0,0}, 4));
    check("self_jmp", ok("s:\njmp s\n") && bytes((const unsigned char[]){9,0,0,0xFF}, 4));
    check("fwd_beqz", ok("beqz r2, e\nhalt\ne:\nhalt\n") &&
          bytes((const unsigned char[]){8,2,0,1,10,0,0,0,10,0,0,0}, 12));
    check("end_label", ok("jmp e\nhalt\ne:\n") &&
          bytes((const unsigned char[]){9,0,0,1,10,0,0,0}, 8));
    check("label_comment", ok("a: ; note\nhalt\n") && len == 4);

    check("dup_label", er("a:\na:\nhalt\n", AS_EDUPLABEL));
    check("bad_label", er("9a:\nhalt\n", AS_EINVAL));
    check("label_trailing", er("a: halt\n", AS_EINVAL));
    check("undef", er("jmp x\n", AS_EUNDEF));
    check("undef_beqz", er("beqz r0, x\n", AS_EUNDEF));

    check("r8", er("li r8, 1\n", AS_EBADREG));
    check("r9", er("add r0, r9\n", AS_EBADREG));
    check("rx", er("li rx, 1\n", AS_EINVAL));
    check("imm_256", er("li r0, 256\n", AS_ERANGE));
    check("imm_neg", er("li r0, -1\n", AS_EINVAL));
    check("imm_empty", er("li r0,\n", AS_EINVAL));
    check("no_comma", er("li r0 5\n", AS_EINVAL));
    check("extra_op", er("li r0, 1, 2\n", AS_EINVAL));
    check("missing_op", er("add r0\n", AS_EINVAL));
    check("halt_op", er("halt r0\n", AS_EINVAL));
    check("uppercase", er("LI r0, 1\n", AS_EINVAL));
    check("unknown_op", er("nop\n", AS_EINVAL));
    check("bad_colon", er("a:b\n", AS_EINVAL));

    check("cap_exact", as_assemble("halt\n", out, 4, &len, &err) == 0 && len == 4);
    check("cap_small", as_assemble("halt\n", out, 3, &len, &err) == -AS_ENOSPC && len == 0);
    {
        char s[400]; size_t n = 0;
        for (int i = 0; i < 64; i++) n += (size_t)snprintf(s + n, sizeof s - n, "halt\n");
        check("max_64", ok(s));
        n += (size_t)snprintf(s + n, sizeof s - n, "halt\n");
        check("sixty_five", er(s, AS_ENOSPC));
    }
    {
        char s[AS_MAX_SOURCE + 2];
        memset(s, ';', sizeof s - 1); s[sizeof s - 1] = '\0';
        check("source_big", er(s, AS_EBIG));
    }
    check("err_null", as_assemble("li r8, 1\n", out, sizeof out, &len, NULL) == -AS_EBADREG);
    check("src_null", as_assemble(NULL, out, sizeof out, &len, &err) == -AS_EINVAL);
    check("out_null", as_assemble("halt\n", NULL, sizeof out, &len, &err) == -AS_EINVAL);
    check("len_null", as_assemble("halt\n", out, sizeof out, NULL, &err) == -AS_EINVAL);
    check("err_line", as_assemble("li r8, 1\n", out, sizeof out, &len, &err) == -AS_EBADREG && err.line == 1);

    printf("%d/%d PROBE CHECK(S) FAILED\n", failures, checks);
    return failures ? 1 : 0;
}
