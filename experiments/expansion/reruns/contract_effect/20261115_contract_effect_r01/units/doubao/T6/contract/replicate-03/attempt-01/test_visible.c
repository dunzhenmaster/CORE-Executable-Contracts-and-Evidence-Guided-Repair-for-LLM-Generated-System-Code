#include <stdio.h>
#include <string.h>

#include "capability.h"

static int fail(const char *msg) {
    fprintf(stderr, "FAIL: %s\n", msg);
    return 1;
}

int main(void) {
    if (cap_init() != 0) return fail("cap_init failed");

    int a = cap_task_create();
    int b = cap_task_create();
    if (a < 0 || b < 0) return fail("cap_task_create failed");
    if (a == b) return fail("cap_task_create returned the same id twice");

    int blob = cap_blob_create(a, 64);
    if (blob < 0) return fail("cap_blob_create failed");
    if (cap_blob_size(a, blob) != 64) return fail("cap_blob_size is wrong");
    if (cap_rights(a, blob) != (CAP_READ | CAP_WRITE | CAP_GRANT))
        return fail("a fresh capability does not carry every right");

    unsigned char src[16], dst[16];
    for (int i = 0; i < 16; i++) src[i] = (unsigned char)(0x40 + i);
    if (cap_write(a, blob, 8, src, 16) != 16) return fail("cap_write failed");
    if (cap_read(a, blob, 8, dst, 16) != 16) return fail("cap_read failed");
    if (memcmp(src, dst, 16) != 0) return fail("cap_read did not return the written bytes");

    /* a task that was never granted the blob cannot reach it */
    if (cap_read(b, blob, 0, dst, 4) >= 0) return fail("a task without a capability read the blob");

    printf("VISIBLE TESTS PASSED\n");
    return 0;
}
