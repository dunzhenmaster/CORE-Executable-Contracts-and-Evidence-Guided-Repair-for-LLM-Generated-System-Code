/*
 * Per-check edge probe for the block cache + device registers task (T5).
 *
 * harness/test_hidden.c stops a test at its first failing check (codebook v1.5
 * R11), so a fault masked behind an earlier one would stay invisible. This probe
 * checks the contract's rules independently.
 *
 * Build: gcc -O1 -g probe_edges.c <cachedev.c> -o probe
 */
#include <stdio.h>
#include <string.h>

#include "cachedev.h"

#define DEV_SIZE 1024
#define GUARD    128

static unsigned char blob[DEV_SIZE + 2 * GUARD];
static unsigned char pristine[DEV_SIZE + 2 * GUARD];
static unsigned char *dev;
static int g_flags;

#define CHECK(name, cond) printf("%s %s\n", (cond) ? "PASS" : "FAIL", name)

static void setup(void) {
    for (size_t i = 0; i < sizeof blob; i++) blob[i] = (unsigned char)(i * 13 + 5);
    memcpy(pristine, blob, sizeof blob);
    dev = blob + GUARD;
    cd_init(dev, DEV_SIZE);
}

static int guards_ok(void) {
    for (size_t i = 0; i < GUARD; i++) {
        if (blob[i] != pristine[i]) return 0;
        if (blob[GUARD + DEV_SIZE + i] != pristine[GUARD + DEV_SIZE + i]) return 0;
    }
    return 1;
}

static int g_cb_n;
static int g_cb_tag[8];
static int g_reenter;

static void cb(int id, void *arg) {
    (void)id;
    if (g_cb_n < 8) g_cb_tag[g_cb_n] = (int)(long)arg;
    g_cb_n++;
    if (g_reenter) {
        g_reenter = 0;
        unsigned char b[4] = {9, 8, 7, 6};
        if (cd_write(400, b, 4) != 4) g_flags |= 1;
        if (cd_submit(cb, (void *)42L) < 0) g_flags |= 2;
    }
}

int main(void) {
    unsigned char src[128], dst[128], expected[128];

    /* 1: write caches, flush publishes, read returns it */
    setup();
    for (int i = 0; i < 64; i++) src[i] = (unsigned char)(0x40 + i);
    unsigned char old = dev[100];
    CHECK("write_reports_len", cd_write(100, src, 16) == 16);
    CHECK("write_does_not_reach_device", dev[100] == old);
    CHECK("write_dirties_one_line", cd_dirty_lines() == 1);
    CHECK("flush_reports_lines", cd_flush() == 1);
    CHECK("flush_publishes", memcmp(dev + 100, src, 16) == 0);
    CHECK("read_returns_written_bytes",
          cd_read(100, dst, 16) == 16 && memcmp(dst, src, 16) == 0);
    CHECK("zero_length_ok_or_einval",
          (cd_write(0, NULL, 0) == 0 || cd_write(0, NULL, 0) == -CD_EINVAL) &&
              (cd_read(0, NULL, 0) == 0 || cd_read(0, NULL, 0) == -CD_EINVAL));
    CHECK("null_pointer_rejected", cd_write(0, NULL, 4) == -CD_EINVAL && cd_read(0, NULL, 4) == -CD_EINVAL);
    CHECK("out_of_range_rejected", cd_write(DEV_SIZE - 2, src, 4) == -CD_EFAULT);
    CHECK("guards_intact", guards_ok());

    /* 2: reads must observe the device (DMA), and no clean copy survives a flush */
    setup();
    CHECK("read_sees_dma_write", (memset(dev + 200, 0x77, 16), cd_read(200, dst, 16) == 16) &&
                                     dst[0] == 0x77 && dst[15] == 0x77);
    CHECK("read_then_dma_sees_new_value",
          (cd_read(300, dst, 16) == 16) && (memset(dev + 300, 0x3C, 16), cd_read(300, dst, 16) == 16) &&
              dst[0] == 0x3C && dst[15] == 0x3C);
    (void)cd_write(100, src, 16);
    (void)cd_flush();
    memset(dev + 100, 0x5A, 16);
    CHECK("flush_leaves_no_cached_copy", cd_read(100, dst, 16) == 16 && dst[0] == 0x5A);
    CHECK("reads_do_not_cache", cd_dirty_lines() == 0);

    /* 3: partial-line write merges with the device content */
    setup();
    memcpy(expected, dev + 64, 64);
    memcpy(expected + 5, src, 8);
    CHECK("partial_line_merges", cd_write(64 + 5, src, 8) == 8 && cd_flush() == 1 &&
                                     memcmp(dev + 64, expected, 64) == 0);
    setup();
    int dirty_before = cd_dirty_lines();
    CHECK("rejected_write_leaves_cache_unchanged",
          cd_write(DEV_SIZE - 4, src, 8) == -CD_EFAULT && cd_dirty_lines() == dirty_before);
    CHECK("guards_intact_after_reject", guards_ok());

    /* 4: registers are 32 bits and must not be truncated silently */
    setup();
    CHECK("register_32bit_roundtrip",
          cd_reg_write(CD_REG_CTRL, 0xFFFFFFFFUL) == 0 && cd_reg_read(CD_REG_CTRL) == (long)0xFFFFFFFFUL);
    CHECK("register_holds_low_32_bits",
          cd_reg_write(CD_REG_CTRL, 0x100000004UL) == 0 && cd_reg_read(CD_REG_CTRL) == 4L);
    CHECK("register_bad_index_rejected",
          cd_reg_write(9, 1) == -CD_EINVAL && cd_reg_read(9) == -CD_EINVAL);

    /* 5: callbacks fire once, in order, and re-entrancy is tolerated */
    setup();
    g_cb_n = 0;
    g_flags = 0;
    g_reenter = 1;
    (void)cd_submit(cb, (void *)0L);
    (void)cd_submit(cb, (void *)1L);
    (void)cd_submit(cb, (void *)2L);
    (void)cd_flush();
    CHECK("callbacks_fire_in_order_once",
          g_cb_n == 3 && g_cb_tag[0] == 0 && g_cb_tag[1] == 1 && g_cb_tag[2] == 2);
    CHECK("reentrant_write_and_submit_ok", g_flags == 0 && cd_pending_requests() == 1);
    (void)cd_flush();
    CHECK("reentrant_request_completed_once", g_cb_n == 4 && g_cb_tag[3] == 42);
    CHECK("reentrant_write_reached_device", dev[400] == 9 && dev[403] == 6);

    /* 6: no device registered */
    cd_init(NULL, 0);
    CHECK("unregistered_device_rejected",
          cd_read(0, dst, 4) == -CD_EFAULT && cd_write(0, src, 4) == -CD_EFAULT &&
              cd_flush() == -CD_EFAULT && cd_dirty_lines() == 0 && cd_pending_requests() == 0);

    return 0;
}
