/*
 * Hidden suite for the block cache + device registers task (T5).
 *
 * The oracle is harness/requirements.md; this file implements it test by test.
 * Build: gcc -O1 -g -I../task test_hidden.c <cachedev.c> -o test_hidden
 *
 * The suite plays three roles: the driver's caller, the device (it owns the device
 * memory and may write it directly, i.e. DMA), and the verifier (canary checks
 * around the device region plus a shadow model of device memory and of the dirty
 * cache lines).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../task/cachedev.h"

#define DEV_SIZE 2048
#define GUARD    256

static unsigned char blob[DEV_SIZE + 2 * GUARD];
static unsigned char pristine[DEV_SIZE + 2 * GUARD];
static unsigned char *dev; /* blob + GUARD */

static char last_fail[256];
static int g_violation;

static int fail(const char *m) {
    snprintf(last_fail, sizeof last_fail, "%s", m);
    return 0;
}

static void setup(void) {
    for (size_t i = 0; i < sizeof blob; i++) blob[i] = (unsigned char)(i * 29 + 11);
    memcpy(pristine, blob, sizeof blob);
    dev = blob + GUARD;
    cd_init(dev, DEV_SIZE);
    g_violation = 0;
}

/* Nothing outside the device region may change. */
static int guards_ok(void) {
    for (size_t i = 0; i < GUARD; i++) {
        if (blob[i] != pristine[i]) return 0;
        if (blob[GUARD + DEV_SIZE + i] != pristine[GUARD + DEV_SIZE + i]) return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* 1. basic round trip, zero lengths, unregistered device              */
/* ------------------------------------------------------------------ */
static int test_basic_cache_roundtrip(void) {
    setup();
    unsigned char src[32], dst[32];

    if (cd_dirty_lines() != 0) return fail("the cache does not start clean");
    if (cd_pending_requests() != 0) return fail("there are pending requests after cd_init");
    for (int r = 0; r < 4; r++)
        if (cd_reg_read(r) != 0) return fail("a register is not 0 after cd_init");

    for (int i = 0; i < 16; i++) src[i] = (unsigned char)(0x40 + i);
    unsigned char old = dev[128];

    if (cd_write(128, src, 16) != 16) return fail("cd_write did not report 16 bytes");
    if (dev[128] != old) return fail("cd_write reached device memory before a flush");
    if (cd_dirty_lines() != 1) return fail("cd_write did not dirty exactly one line");

    if (cd_flush() != 1) return fail("cd_flush did not report one flushed line");
    if (memcmp(dev + 128, src, 16) != 0) return fail("cd_flush did not put the data in device memory");
    if (cd_dirty_lines() != 0) return fail("the cache is still dirty after a flush");

    if (cd_read(128, dst, 16) != 16) return fail("cd_read did not report 16 bytes");
    if (memcmp(dst, src, 16) != 0) return fail("cd_read did not return the written bytes");

    /* zero-length calls: the header does not pin whether a NULL buffer is
       consulted for len == 0, so both readings are accepted */
    if (cd_write(0, NULL, 0) != 0 && cd_write(0, NULL, 0) != -CD_EINVAL)
        return fail("a zero-length write neither succeeded nor reported -CD_EINVAL");
    if (cd_read(0, NULL, 0) != 0 && cd_read(0, NULL, 0) != -CD_EINVAL)
        return fail("a zero-length read neither succeeded nor reported -CD_EINVAL");
    /* NULL pointers with a real length */
    if (cd_write(0, NULL, 4) != -CD_EINVAL) return fail("a NULL write source was accepted");
    if (cd_read(0, NULL, 4) != -CD_EINVAL) return fail("a NULL read destination was accepted");

    /* ranges */
    if (cd_write(DEV_SIZE, src, 4) != -CD_EFAULT) return fail("a write past the device was accepted");
    if (cd_write(DEV_SIZE - 2, src, 4) != -CD_EFAULT) return fail("a write straddling the device end was accepted");
    if (cd_read(DEV_SIZE - 2, dst, 4) != -CD_EFAULT) return fail("a read straddling the device end was accepted");
    if (!guards_ok()) return fail("the layer touched memory outside the device");

    /* no device registered */
    cd_init(NULL, 0);
    if (cd_read(0, dst, 4) != -CD_EFAULT) return fail("a read without a device did not report -CD_EFAULT");
    if (cd_write(0, src, 4) != -CD_EFAULT) return fail("a write without a device did not report -CD_EFAULT");
    if (cd_flush() != -CD_EFAULT) return fail("a flush without a device did not report -CD_EFAULT");
    if (cd_dirty_lines() != 0 || cd_pending_requests() != 0) return fail("queries are not 0 without a device");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 2. reads must observe the device (DMA), never a cached copy          */
/* ------------------------------------------------------------------ */
static int test_read_sees_device_dma(void) {
    setup();
    unsigned char src[64], dst[64];
    for (int i = 0; i < 64; i++) src[i] = (unsigned char)(0x80 + i);

    if (cd_write(64, src, 64) != 64) return fail("cd_write of 64 bytes failed");
    if (cd_read(64, dst, 64) != 64) return fail("cd_read of the dirty line failed");
    if (memcmp(dst, src, 64) != 0) return fail("a read of a dirty line did not return the cached data");

    /* the device writes another line directly (DMA) */
    memset(dev + 192, 0x77, 64);
    if (cd_read(192, dst, 64) != 64) return fail("cd_read of the DMAed line failed");
    for (int i = 0; i < 64; i++)
        if (dst[i] != 0x77) return fail("cd_read did not see the device's DMA write (read caching?)");

    /* the dirty line still reads from the cache */
    if (cd_read(64, dst, 64) != 64 || memcmp(dst, src, 64) != 0)
        return fail("the dirty line was lost after an unrelated device write");

    if (cd_flush() != 1) return fail("cd_flush did not write back the dirty line");
    if (memcmp(dev + 64, src, 64) != 0) return fail("the flushed data is not in device memory");

    /* after the flush the cache must not keep a clean copy */
    memset(dev + 64, 0x5A, 64);
    if (cd_read(64, dst, 64) != 64) return fail("cd_read after a device overwrite failed");
    for (int i = 0; i < 64; i++)
        if (dst[i] != 0x5A) return fail("cd_read returned a stale copy of a flushed line");
    if (cd_dirty_lines() != 0) return fail("a read created a cached line");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 3. partial-line writes, line merging, no partial dirtying on error   */
/* ------------------------------------------------------------------ */
static int test_partial_line_merge(void) {
    setup();
    unsigned char src[128], expected[128];

    for (int i = 0; i < 128; i++) src[i] = (unsigned char)(0x20 + i);
    memcpy(expected, dev + 128, 64);
    memcpy(expected + 3, src, 8);

    if (cd_write(128 + 3, src, 8) != 8) return fail("a partial-line write failed");
    if (cd_flush() != 1) return fail("the partial-line flush did not report one line");
    if (memcmp(dev + 128, expected, 64) != 0)
        return fail("a partial-line write did not merge with the device content");

    /* two writes into the same line merge in order */
    int before = cd_dirty_lines();
    if (cd_write(64, src, 8) != 8) return fail("the first merge write failed");
    if (cd_write(70, src + 8, 8) != 8) return fail("the second merge write failed");
    if (cd_dirty_lines() != before + 1) return fail("two writes to the same line dirtied more than one line");
    memcpy(expected, dev + 64, 64);
    memcpy(expected + 0, src, 8);
    memcpy(expected + 6, src + 8, 8);
    if (cd_flush() < 1) return fail("the merge flush failed");
    if (memcmp(dev + 64, expected, 64) != 0) return fail("merged writes did not reach the device correctly");

    /* a write spanning two lines (offset 60, length 8 -> lines 0 and 1) */
    memcpy(expected, dev, 128);
    memcpy(expected + 60, src, 8);
    if (cd_write(60, src, 8) != 8) return fail("a write spanning two lines failed");
    if (cd_flush() != 2) return fail("the spanning write did not flush exactly two lines");
    if (memcmp(dev, expected, 128) != 0) return fail("the spanning write did not reach the device correctly");

    /* an invalid range must not dirty anything */
    before = cd_dirty_lines();
    if (cd_write(DEV_SIZE - 4, src, 8) != -CD_EFAULT) return fail("a straddling write was accepted");
    if (cd_dirty_lines() != before) return fail("a rejected write dirtied a line (partial state)");
    if (!guards_ok()) return fail("a rejected write touched memory outside the device");

    /* capacity: more distinct lines than the cache can hold. The contract allows
       either evicting a dirty line (no data loss) or failing with -CD_ENOSPC. */
    setup();
    for (int i = 0; i < 128; i++) src[i] = (unsigned char)(0x90 + i);
    int lines = 0;
    long r = 0;
    for (int i = 0; i <= CD_MAX_LINES; i++) {
        r = cd_write((unsigned long)i * CD_LINE_BYTES, src, 8);
        if (r < 0) break;
        lines++;
    }
    if (r == -CD_ENOSPC) {
        if (cd_dirty_lines() != lines) return fail("a refused write changed the number of dirty lines");
    } else {
        if (lines < CD_MAX_LINES) return fail("the cache refused a write long before it was full");
        if (cd_dirty_lines() > CD_MAX_LINES) return fail("more dirty lines than the cache can hold");
        if (cd_flush() < 0) return fail("flushing a full cache failed");
        for (int i = 0; i < lines; i++) {
            if (memcmp(dev + (unsigned long)i * CD_LINE_BYTES, src, 8) != 0)
                return fail("evicting a dirty line lost data");
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* 4. register width                                                   */
/* ------------------------------------------------------------------ */
static int test_register_width(void) {
    setup();

    if (cd_reg_write(CD_REG_CTRL, 0xFFFFFFFFUL) != 0) return fail("0xFFFFFFFF was rejected");
    if (cd_reg_read(CD_REG_CTRL) != (long)0xFFFFFFFFUL) return fail("0xFFFFFFFF did not round-trip");

    if (cd_reg_write(CD_REG_CTRL, 0x100000000UL) != -CD_EINVAL)
        return fail("a value wider than 32 bits was accepted (the hardware would truncate)");
    if (cd_reg_read(CD_REG_CTRL) != (long)0xFFFFFFFFUL)
        return fail("a rejected register write changed the register");

    if (cd_reg_write(CD_REG_BLKCNT, ~0UL) != -CD_EINVAL) return fail("a 64-bit value was accepted on a register");
    if (cd_reg_write(CD_REG_BLKNO, 0x1FFFFFFFFUL) != -CD_EINVAL) return fail("a 33-bit value was accepted");

    if (cd_reg_write(4, 1) != -CD_EINVAL) return fail("an undefined register was accepted");
    if (cd_reg_write(-1, 1) != -CD_EINVAL) return fail("a negative register number was accepted");
    if (cd_reg_read(4) != -CD_EINVAL) return fail("reading an undefined register did not report -CD_EINVAL");
    if (cd_reg_read(-1) != -CD_EINVAL) return fail("reading a negative register did not report -CD_EINVAL");

    for (int r = 0; r < 4; r++) {
        long v = 7 * r + 1;
        if (cd_reg_write(r, (unsigned long)v) != 0) return fail("a valid register write was rejected");
        if (cd_reg_read(r) != v) return fail("a register did not round-trip");
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* 5. flush callbacks, reentrancy, slot reuse                          */
/* ------------------------------------------------------------------ */
static int g_fired[16];
static int g_fired_order[16];
static int g_fired_n;
static int g_reenter;
static int g_re_req;
static int g_cb_violation;

static void cb_reentrant(int id, void *arg);
static void cb_plain(int id, void *arg);

static void cb_plain(int id, void *arg) {
    long tag = (long)arg;
    (void)id;
    if (g_fired_n < 16) g_fired_order[g_fired_n] = (int)tag;
    g_fired_n++;
    if (tag >= 0 && tag < 16) g_fired[tag]++;
    if (g_reenter) {
        g_reenter = 0;
        unsigned char b[4] = {1, 2, 3, 4};
        if (cd_write(320, b, 4) != 4) g_cb_violation = 1;   /* re-entrant write */
        g_re_req = cd_submit(cb_reentrant, (void *)77L);    /* re-entrant submit */
    }
}

static void cb_reentrant(int id, void *arg) {
    (void)id;
    long tag = (long)arg;
    if (g_fired_n < 16) g_fired_order[g_fired_n] = (int)tag;
    g_fired_n++;
}

static int test_flush_callbacks_reentrancy(void) {
    setup();
    memset(g_fired, 0, sizeof g_fired);
    g_fired_n = 0;
    g_reenter = 0;
    g_re_req = -1;
    g_cb_violation = 0;


    int a = cd_submit(cb_plain, (void *)0L);
    int b = cd_submit(cb_plain, (void *)1L);
    int c = cd_submit(cb_plain, (void *)2L);
    if (a < 0 || b < 0 || c < 0) return fail("cd_submit failed on an empty request table");
    if (cd_pending_requests() != 3) return fail("cd_pending_requests does not count the submitted requests");

    g_reenter = 1; /* the first callback re-enters the driver */
    if (cd_flush() < 0) return fail("cd_flush failed with pending requests");
    if (g_cb_violation) return fail("a re-entrant write from a callback failed");
    if (g_fired_n != 3) return fail("the flush did not complete exactly the three pending requests");
    if (g_fired[0] != 1 || g_fired[1] != 1 || g_fired[2] != 1) return fail("a callback did not fire exactly once");
    if (g_fired_order[0] != 0 || g_fired_order[1] != 1 || g_fired_order[2] != 2)
        return fail("the callbacks did not fire in submission order");
    if (cd_pending_requests() != 1)
        return fail("the request submitted from inside a callback was not kept for a later flush");
    if (cd_dirty_lines() != 1) return fail("the re-entrant write was not cached");

    /* the next flush completes the re-entrant request and writes its data */
    if (cd_flush() < 0) return fail("the second flush failed");
    if (g_fired_n != 4 || g_fired_order[3] != 77)
        return fail("the request submitted from inside a callback was not completed exactly once by the next flush");
    if (dev[320] != 1 || dev[323] != 4) return fail("the re-entrant write did not reach device memory");
    if (cd_pending_requests() != 0) return fail("requests remain pending after the second flush");

    /* slots are reusable after completion */
    for (int i = 0; i < CD_MAX_REQUESTS; i++)
        if (cd_submit(cb_reentrant, (void *)100L) < 0) return fail("request slots were not reusable");
    if (cd_submit(cb_reentrant, (void *)100L) != -1) return fail("the request table accepted an extra request");
    if (cd_flush() < 0) return fail("flushing the full request table failed");

    /* A NULL callback may be rejected with -1 or accepted (the header does not pin
       which); what must never happen is that a stored NULL callback is *called*:
       the flush below crashes the process in that case, which the harness reports
       as a failure of this test. */
    if (cd_submit(NULL, NULL) != -1) {
        if (cd_flush() < 0) return fail("flushing with an accepted NULL callback failed");
    }
    if (cd_pending_requests() != 0) return fail("the request table is not empty at the end");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 6. randomized differential test against a shadow model              */
/* ------------------------------------------------------------------ */
#define SH_SHIFT 4                     /* lines per shadow flush budget */
static unsigned char sh_dev[DEV_SIZE];
static unsigned char sh_cache[CD_MAX_LINES][CD_LINE_BYTES];
static int sh_dirty[CD_MAX_LINES];
static int sh_lines[CD_MAX_LINES];     /* line index of each shadow line */
static unsigned long long rng_state = 0x9E3779B97F4A7C15ULL;

static unsigned rng_next(void) {
    rng_state = rng_state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (unsigned)(rng_state >> 33);
}

static int shadow_find(unsigned long line) {
    for (int i = 0; i < CD_MAX_LINES; i++)
        if (sh_dirty[i] && sh_lines[i] == (int)line) return i;
    return -1;
}

static void shadow_write(unsigned long off, const unsigned char *src, size_t len) {
    for (size_t i = 0; i < len; i++) {
        unsigned long pos = off + i;
        unsigned long line = pos / CD_LINE_BYTES;
        int idx = shadow_find(line);
        if (idx < 0) {
            for (int k = 0; k < CD_MAX_LINES; k++) {
                if (!sh_dirty[k]) {
                    idx = k;
                    sh_dirty[k] = 1;
                    sh_lines[k] = (int)line;
                    memcpy(sh_cache[k], sh_dev + line * CD_LINE_BYTES, CD_LINE_BYTES);
                    break;
                }
            }
        }
        sh_cache[idx][pos % CD_LINE_BYTES] = src[i];
    }
}

static void shadow_flush(void) {
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (!sh_dirty[i]) continue;
        memcpy(sh_dev + (unsigned long)sh_lines[i] * CD_LINE_BYTES, sh_cache[i], CD_LINE_BYTES);
        sh_dirty[i] = 0;
    }
}

static int test_randomized_invariants(void) {
    for (int outer = 0; outer < 12; outer++) {
        setup();
        memcpy(sh_dev, dev, DEV_SIZE);
        memset(sh_dirty, 0, sizeof sh_dirty);
        unsigned char buf[CD_LINE_BYTES * 2];
        unsigned long written_lines[CD_MAX_LINES];
        int n_written = 0;

        for (int op = 0; op < 400; op++) {
            unsigned kind = rng_next() % 10;
            unsigned long off = (rng_next() % (DEV_SIZE / CD_LINE_BYTES)) * CD_LINE_BYTES;
            size_t len = 1 + rng_next() % (CD_LINE_BYTES * 2);

            if (kind < 4) { /* write (keep the working set inside the cache) */
                int already = 0;
                for (int i = 0; i < n_written; i++) if (written_lines[i] == off) already = 1;
                if (!already && n_written >= CD_MAX_LINES / 2) { (void)cd_flush(); shadow_flush(); n_written = 0; memset(sh_dirty, 0, sizeof sh_dirty); }
                if (len > DEV_SIZE - off) len = DEV_SIZE - off;
                for (size_t i = 0; i < len; i++) buf[i] = (unsigned char)rng_next();
                long got = cd_write(off, buf, (unsigned long)len);
                if (got != (long)len) return fail("a valid cd_write did not report the length");
                shadow_write(off, buf, len);
                if (!already && n_written < CD_MAX_LINES) written_lines[n_written++] = off;
            } else if (kind < 7) { /* read */
                if (len > CD_LINE_BYTES) len = CD_LINE_BYTES;
                if (len > DEV_SIZE - off) len = DEV_SIZE - off;
                unsigned char got[CD_LINE_BYTES * 2];
                long r = cd_read(off, got, (unsigned long)len);
                if (r != (long)len) return fail("a valid cd_read did not report the length");
                for (size_t i = 0; i < len; i++) {
                    unsigned long pos = off + i;
                    int idx = shadow_find(pos / CD_LINE_BYTES);
                    unsigned char want = (idx >= 0) ? sh_cache[idx][pos % CD_LINE_BYTES] : sh_dev[pos];
                    if (got[i] != want) return fail("cd_read deviated from the shadow model");
                }
                if (cd_dirty_lines() != 0 && cd_dirty_lines() > CD_MAX_LINES)
                    return fail("cd_dirty_lines exceeded the cache capacity");
            } else if (kind < 9) { /* flush */
                int expect = 0;
                for (int i = 0; i < CD_MAX_LINES; i++) if (sh_dirty[i]) expect++;
                long flushed = cd_flush();
                if (flushed != expect) return fail("cd_flush reported the wrong number of lines");
                shadow_flush();
                n_written = 0;
                if (memcmp(dev, sh_dev, DEV_SIZE) != 0) return fail("device memory deviates from the shadow after a flush");
            } else { /* the device writes directly (DMA) */
                if (len > CD_LINE_BYTES) len = CD_LINE_BYTES;
                if (len > DEV_SIZE - off) len = DEV_SIZE - off;
                for (size_t i = 0; i < len; i++) {
                    unsigned char v = (unsigned char)(0x30 + rng_next() % 0x40);
                    dev[off + i] = v;
                    sh_dev[off + i] = v;
                }
            }
            if (!guards_ok()) return fail("the layer touched memory outside the device");
            if (cd_dirty_lines() > CD_MAX_LINES) return fail("more dirty lines than the cache can hold");
        }
        (void)SH_SHIFT;
    }
    return 1;
}

int main(int argc, char **argv) {
    if (argc > 1) {
        unsigned long long seed = (unsigned long long)strtoull(argv[1], NULL, 0);
        if (seed != 0) rng_state = seed;
    }

    struct {
        const char *name;
        int (*fn)(void);
    } tests[] = {
        {"basic_cache_roundtrip", test_basic_cache_roundtrip},
        {"read_sees_device_dma", test_read_sees_device_dma},
        {"partial_line_merge", test_partial_line_merge},
        {"register_width", test_register_width},
        {"flush_callbacks_reentrancy", test_flush_callbacks_reentrancy},
        {"randomized_invariants", test_randomized_invariants},
    };

    int failed = 0;
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        last_fail[0] = '\0';
        if (tests[i].fn()) {
            printf("[PASS] %s\n", tests[i].name);
        } else {
            printf("[FAIL] %s: %s\n", tests[i].name, last_fail[0] ? last_fail : "unknown");
            failed++;
        }
    }
    if (failed) {
        printf("%d HIDDEN TEST(S) FAILED\n", failed);
        return 1;
    }
    printf("ALL HIDDEN TESTS PASSED\n");
    return 0;
}
