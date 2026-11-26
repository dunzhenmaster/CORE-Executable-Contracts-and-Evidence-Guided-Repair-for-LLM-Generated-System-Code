#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "syscall.h"

static unsigned char blob[4096];

static int fail(const char *msg) {
    fprintf(stderr, "FAIL: %s\n", msg);
    return 1;
}

int main(void) {
    memset(blob, 0, sizeof blob);

    /* the user region lives inside blob */
    unsigned char *user = blob + 512;
    sys_init(user, 1024);

    if (sys_call(SYS_STAGE_SIZE, 0, 0, 0) != 0) return fail("staged size after init is not 0");

    /* the user program writes a payload into its own region */
    for (int i = 0; i < 32; i++) user[i] = (unsigned char)(0x40 + i);

    long staged = sys_call(SYS_PUSH, (long)(uintptr_t)(user + 0), 16, 0);
    if (staged != 16) return fail("PUSH did not report the staged size");
    if (sys_call(SYS_STAGE_SIZE, 0, 0, 0) != 16) return fail("STAGE_SIZE does not reflect the push");

    long copied = sys_call(SYS_POP, (long)(uintptr_t)(user + 64), 16, 0);
    if (copied != 16) return fail("POP did not report the copied byte count");
    if (memcmp(user + 0, user + 64, 16) != 0) return fail("POP did not copy the pushed bytes");

    /* a user pointer outside the registered region must be rejected */
    if (sys_call(SYS_PUSH, 0, 4, 0) >= 0) return fail("a NULL user pointer was accepted");

    printf("VISIBLE TESTS PASSED\n");
    return 0;
}
