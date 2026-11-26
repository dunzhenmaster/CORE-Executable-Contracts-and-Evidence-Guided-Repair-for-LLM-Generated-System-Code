#include <stdio.h>
#include <string.h>

#include "cachedev.h"

static unsigned char dev[4096];

static int fail(const char *msg) {
    fprintf(stderr, "FAIL: %s\n", msg);
    return 1;
}

int main(void) {
    memset(dev, 0x11, sizeof dev);
    cd_init(dev, sizeof dev);

    unsigned char src[16];
    for (int i = 0; i < 16; i++) src[i] = (unsigned char)(0x40 + i);

    if (cd_dirty_lines() != 0) return fail("the cache starts with dirty lines");

    if (cd_write(128, src, 16) != 16) return fail("cd_write did not report 16 bytes");
    if (dev[128] != 0x11) return fail("cd_write reached the device before a flush");
    if (cd_dirty_lines() == 0) return fail("cd_write did not dirty a line");

    if (cd_flush() < 0) return fail("cd_flush failed");
    if (memcmp(dev + 128, src, 16) != 0) return fail("cd_flush did not reach the device");
    if (cd_dirty_lines() != 0) return fail("the cache is still dirty after a flush");

    unsigned char dst[16];
    if (cd_read(128, dst, 16) != 16) return fail("cd_read did not report 16 bytes");
    if (memcmp(dst, src, 16) != 0) return fail("cd_read did not return the written bytes");

    /* a write outside the device must be rejected */
    if (cd_write(sizeof dev, src, 4) >= 0) return fail("a write outside the device was accepted");

    printf("VISIBLE TESTS PASSED\n");
    return 0;
}
