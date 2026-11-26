#include <stdio.h>
#include <string.h>

#include "as.h"

int main(void) {
    const char *src =
        "start:\n"
        "  li r0, 5\n"
        "  add r1, r0\n"
        "  jmp done\n"
        "  halt\n"
        "done:\n"
        "  halt\n";
    unsigned char out[AS_OUT_BYTES];
    size_t len = 0;
    as_error err = {0, 0};
    const unsigned char want[] = {
        1, 0, 0, 5,
        2, 1, 0, 0,
        9, 0, 0, 1,
        10, 0, 0, 0,
        10, 0, 0, 0,
    };

    if (as_assemble(src, out, sizeof out, &len, &err) != 0) {
        fprintf(stderr, "FAIL: assemble error line %d code %d\n", err.line, err.code);
        return 1;
    }
    if (len != sizeof want) { fprintf(stderr, "FAIL: length %zu\n", len); return 1; }
    if (memcmp(out, want, sizeof want) != 0) { fprintf(stderr, "FAIL: encoding\n"); return 1; }
    printf("VISIBLE TESTS PASSED\n");
    return 0;
}
