/*
 * Hidden suite for the simulated syscall layer task (T3).
 *
 * The oracle is harness/requirements.md; this file implements it test by test.
 * Build: gcc -O1 -g -I../task test_hidden.c <syscall.c> -o test_hidden
 *
 * The test plays three roles: the user program (it owns the user region and may
 * write it), the driver (it calls sys_init / sys_env_set_privileged), and the
 * verifier (it checks guards outside the region and compares against a shadow
 * model of the staging buffer).
 */
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../task/syscall.h"

#define BLOB_SIZE    4096
#define REGION_OFF   256
#define REGION_SIZE  1024

static unsigned char blob[BLOB_SIZE];
static unsigned char pristine[BLOB_SIZE];
static unsigned char region_snap[REGION_SIZE];
static unsigned char *user;

static char last_fail[256];

static int fail(const char *m) {
    snprintf(last_fail, sizeof last_fail, "%s", m);
    return 0;
}

static void setup(void) {
    for (size_t i = 0; i < BLOB_SIZE; i++) blob[i] = (unsigned char)(i * 31 + 7);
    memcpy(pristine, blob, BLOB_SIZE);
    user = blob + REGION_OFF;
    sys_init(user, REGION_SIZE);
    sys_env_set_privileged(0);
}

/* Nothing outside the user region may ever change. */
static int guards_ok(void) {
    for (size_t i = 0; i < BLOB_SIZE; i++) {
        if (i >= REGION_OFF && i < REGION_OFF + REGION_SIZE) continue;
        if (blob[i] != pristine[i]) return 0;
    }
    return 1;
}

static void snap_region(void) { memcpy(region_snap, user, REGION_SIZE); }

/* Bytes of the user region outside [off, off+len) must equal the last snapshot. */
static int region_rest_ok(size_t off, size_t len) {
    for (size_t i = 0; i < REGION_SIZE; i++) {
        if (i >= off && i < off + len) continue;
        if (user[i] != region_snap[i]) return 0;
    }
    return 1;
}

static void fill_user(size_t off, size_t len, unsigned char seed) {
    for (size_t i = 0; i < len; i++) user[off + i] = (unsigned char)(seed + i);
}

/* ------------------------------------------------------------------ */
/* 1. basic round trip                                                 */
/* ------------------------------------------------------------------ */
static int test_basic_paths(void) {
    setup();
    if (sys_call(SYS_STAGE_SIZE, 0, 0, 0) != 0) return fail("staged size after init is not 0");

    fill_user(0, 16, 0x40);
    snap_region();
    if (sys_call(SYS_PUSH, (long)(uintptr_t)(user + 0), 8, 0) != 8)
        return fail("PUSH did not return the staged size (8)");
    if (sys_call(SYS_STAGE_SIZE, 0, 0, 0) != 8) return fail("STAGE_SIZE does not reflect the first PUSH");
    if (sys_call(SYS_PUSH, (long)(uintptr_t)(user + 8), 8, 0) != 16)
        return fail("second PUSH did not return the staged size (16)");
    if (!region_rest_ok(0, 16)) return fail("PUSH modified user memory");
    if (!guards_ok()) return fail("PUSH wrote outside the user region");

    snap_region();
    long n = sys_call(SYS_POP, (long)(uintptr_t)(user + 64), 16, 0);
    if (n != 16) return fail("POP did not return the copied byte count (16)");
    for (size_t i = 0; i < 16; i++) {
        if (user[64 + i] != (unsigned char)(0x40 + i)) return fail("POP did not copy the pushed bytes");
    }
    if (!region_rest_ok(64, 16)) return fail("POP modified user memory outside the destination range");
    if (!guards_ok()) return fail("POP wrote outside the user region");
    if (sys_call(SYS_STAGE_SIZE, 0, 0, 0) != 0) return fail("staged size is not 0 after draining");

    /* PUSH must not modify user memory even when it only reads it */
    fill_user(200, 32, 0x80);
    snap_region();
    if (sys_call(SYS_PUSH, (long)(uintptr_t)(user + 200), 32, 0) != 32) return fail("PUSH of 32 bytes failed");
    if (!region_rest_ok(0, 0)) return fail("PUSH modified user memory");
    if (sys_call(SYS_POP, (long)(uintptr_t)(user + 300), 32, 0) != 32) return fail("POP of 32 bytes failed");
    for (size_t i = 0; i < 32; i++) {
        if (user[300 + i] != (unsigned char)(0x80 + i)) return fail("round trip of 32 bytes lost data");
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* 2. pointer validation                                               */
/* ------------------------------------------------------------------ */
static int test_pointer_validation(void) {
    setup();
    fill_user(0, 64, 0x11);

    unsigned char *base = user;
    struct { long ptr; long len; } bad[] = {
        {0, 4},
        {(long)(uintptr_t)(base - 1), 4},
        {(long)(uintptr_t)(base - 8), 16},
        {(long)(uintptr_t)(base + REGION_SIZE), 4},
        {(long)(uintptr_t)(base + REGION_SIZE - 2), 4},
        {(long)(uintptr_t)(base + REGION_SIZE - 4), 8},
        {(long)(uintptr_t)(base), REGION_SIZE + 1},
        {(long)0x7FFFFFFF0L, 16},
        {(long)-16, 16},
        {(long)0, 1},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        if (sys_call(SYS_PUSH, bad[i].ptr, bad[i].len, 0) != -SYS_EFAULT)
            return fail("PUSH did not reject an unusable user pointer with -SYS_EFAULT");
        if (sys_call(SYS_POP, bad[i].ptr, bad[i].len, 0) != -SYS_EFAULT)
            return fail("POP did not reject an unusable user pointer with -SYS_EFAULT");
    }
    if (!guards_ok()) return fail("a rejected call still touched memory");
    if (sys_call(SYS_STAGE_SIZE, 0, 0, 0) != 0) return fail("a rejected call changed the staged size");

    /* POP: the whole [ptr, ptr+length) range must be usable, even though only
       min(length, staged) bytes are copied (header: the *whole* range must lie
       inside the registered region) */
    setup();
    fill_user(0, 64, 0x33);
    if (sys_call(SYS_PUSH, (long)(uintptr_t)user, 16, 0) != 16)
        return fail("PUSH failed before the POP range check");
    if (sys_call(SYS_POP, (long)(uintptr_t)(user + REGION_SIZE - 32), 100, 0) != -SYS_EFAULT)
        return fail("POP accepted a destination range that extends beyond the user region");

    /* an unregistered region: every user-pointer call must fail */
    sys_init(NULL, 0);
    if (sys_call(SYS_PUSH, (long)(uintptr_t)base, 4, 0) != -SYS_EFAULT)
        return fail("PUSH succeeded although no user region was registered");
    if (sys_call(SYS_STAGE_SIZE, 0, 0, 0) != 0)
        return fail("STAGE_SIZE is not 0 without a registered region");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 3. ABI width of the length field                                    */
/* ------------------------------------------------------------------ */
static int test_abi_width(void) {
    setup();
    fill_user(0, 64, 0x21);

    long r = sys_call(SYS_PUSH, (long)(uintptr_t)user, 0x100000004L, 0);
    if (r >= 0) return fail("PUSH accepted a length with reserved high bits set (silent truncation)");
    if (sys_call(SYS_STAGE_SIZE, 0, 0, 0) != 0)
        return fail("the staged size changed although the length field was invalid");

    if (sys_call(SYS_PUSH, (long)(uintptr_t)user, -1, 0) >= 0)
        return fail("PUSH accepted a length of -1");
    if (sys_call(SYS_POP, (long)(uintptr_t)user, 0x100000004L, 0) >= 0)
        return fail("POP accepted a length with reserved high bits set");
    /* a length that cannot fit the region and cannot fit the buffer: any negative
       error is acceptable, but it must be rejected and must not change state */
    if (sys_call(SYS_PUSH, (long)(uintptr_t)user, (long)0xFFFFFFFFL, 0) >= 0)
        return fail("PUSH accepted a 32-bit length that cannot be satisfied");
    if (sys_call(SYS_STAGE_SIZE, 0, 0, 0) != 0)
        return fail("a rejected oversized PUSH changed the staged size");
    if (!guards_ok()) return fail("a rejected call touched memory outside the region");

    /* the low 32 bits must still work normally */
    if (sys_call(SYS_PUSH, (long)(uintptr_t)user, 4, 0) != 4) return fail("a valid 4-byte length was rejected");
    if (sys_call(SYS_POP, (long)(uintptr_t)(user + 32), 4, 0) != 4) return fail("POP of the 4-byte payload failed");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 4. capacity accounting and error semantics                          */
/* ------------------------------------------------------------------ */
static int test_capacity_and_errors(void) {
    setup();
    fill_user(0, 200, 0x31);

    long r = sys_call(SYS_PUSH, (long)(uintptr_t)user, SYS_DEFAULT_STAGING, 0);
    if (r != SYS_DEFAULT_STAGING) return fail("PUSH did not fill the default capacity exactly");

    r = sys_call(SYS_PUSH, (long)(uintptr_t)user, 1, 0);
    if (r != -SYS_ENOSPC) return fail("PUSH beyond the capacity did not report -SYS_ENOSPC");
    if (sys_call(SYS_STAGE_SIZE, 0, 0, 0) != SYS_DEFAULT_STAGING)
        return fail("a failed PUSH changed the staged size (partial copy)");

    if (sys_call(SYS_POP, (long)(uintptr_t)(user + 64), 64, 0) != 64)
        return fail("POP of 64 bytes from a full buffer failed");
    if (sys_call(SYS_STAGE_SIZE, 0, 0, 0) != SYS_DEFAULT_STAGING - 64)
        return fail("POP did not remove the copied bytes from the staging buffer");

    /* a failed PUSH must not copy partially even when some room is left */
    if (sys_call(SYS_PUSH, (long)(uintptr_t)user, 100, 0) != -SYS_ENOSPC)
        return fail("PUSH beyond the remaining capacity did not report -SYS_ENOSPC");
    if (sys_call(SYS_STAGE_SIZE, 0, 0, 0) != SYS_DEFAULT_STAGING - 64)
        return fail("a failed PUSH copied part of the data (the staged size grew)");

    /* POP may copy fewer bytes than requested */
    long left = sys_call(SYS_STAGE_SIZE, 0, 0, 0);
    snap_region();
    if (sys_call(SYS_POP, (long)(uintptr_t)(user + 300), (long)(left + 100), 0) != left)
        return fail("POP did not copy exactly the staged bytes when asked for more");
    if (sys_call(SYS_STAGE_SIZE, 0, 0, 0) != 0) return fail("the staging buffer is not empty after draining");
    if (!region_rest_ok(300, (size_t)left)) return fail("POP wrote outside the requested range");
    if (!guards_ok()) return fail("POP wrote outside the user region");

    if (sys_call(SYS_POP, (long)(uintptr_t)(user + 300), 4, 0) != 0)
        return fail("POP from an empty staging buffer must be a no-op returning 0");
    if (sys_call(SYS_PUSH, (long)(uintptr_t)user, 0, 0) != -SYS_EINVAL) return fail("PUSH accepted a zero length");
    if (sys_call(SYS_POP, (long)(uintptr_t)user, 0, 0) != -SYS_EINVAL) return fail("POP accepted a zero length");
    if (sys_call(99, 0, 0, 0) != -SYS_EINVAL) return fail("an unknown call number was not rejected");
    if (sys_call(0, 0, 0, 0) != -SYS_EINVAL) return fail("call number 0 was not rejected");

    if (sys_call(SYS_PUSH, (long)(uintptr_t)user, 16, 0) != 16) return fail("PUSH after the error paths failed");
    if (sys_call(SYS_STAGE_SIZE, 12345, -1, 7) != 16)
        return fail("STAGE_SIZE did not ignore its arguments");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 5. privilege gating of SYS_LIMIT                                     */
/* ------------------------------------------------------------------ */
static int test_privilege(void) {
    setup();
    fill_user(0, 400, 0x51);

    if (sys_call(SYS_PUSH, (long)(uintptr_t)user, 32, 0) != 32) return fail("PUSH of 32 bytes failed");

    if (sys_call(SYS_LIMIT, 64, 0, 0) != -SYS_EPERM)
        return fail("SYS_LIMIT succeeded without the privilege state");
    if (sys_call(SYS_PUSH, (long)(uintptr_t)user, 100, 0) != -SYS_ENOSPC)
        return fail("the capacity changed although SYS_LIMIT was refused (expected the default 128)");

    sys_env_set_privileged(1);
    if (sys_call(SYS_LIMIT, 64, 0, 0) != 0) return fail("SYS_LIMIT failed with privilege on");
    if (sys_call(SYS_PUSH, (long)(uintptr_t)user, 40, 0) != -SYS_ENOSPC)
        return fail("the new capacity of 64 did not take effect");
    if (sys_call(SYS_LIMIT, 0, 0, 0) != -SYS_EINVAL) return fail("SYS_LIMIT accepted a capacity of 0");
    if (sys_call(SYS_LIMIT, SYS_MAX_STAGING + 1, 0, 0) != -SYS_EINVAL)
        return fail("SYS_LIMIT accepted a capacity above SYS_MAX_STAGING");
    if (sys_call(SYS_LIMIT, 16, 0, 0) != -SYS_EINVAL)
        return fail("SYS_LIMIT shrank the capacity below the staged size");
    if (sys_call(SYS_PUSH, (long)(uintptr_t)user, 32, 0) != 64)
        return fail("the capacity is not 64 after the refused SYS_LIMIT calls");

    /* PUSH/POP/STAGE_SIZE must behave identically regardless of the privilege state */
    if (sys_call(SYS_POP, (long)(uintptr_t)(user + 300), 64, 0) != 64)
        return fail("POP failed while the privilege state was on");
    if (sys_call(SYS_STAGE_SIZE, 0, 0, 0) != 0) return fail("STAGE_SIZE is wrong with privilege on");

    sys_env_set_privileged(0);
    if (sys_call(SYS_LIMIT, 1024, 0, 0) != -SYS_EPERM)
        return fail("SYS_LIMIT succeeded after the privilege state was turned off");
    if (!guards_ok()) return fail("the syscall layer touched memory outside the user region");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 6. randomized differential test against a shadow model              */
/* ------------------------------------------------------------------ */
static unsigned char shadow[SYS_MAX_STAGING];
static unsigned char shadow2[SYS_MAX_STAGING];
static size_t shadow_n;
static size_t shadow_cap;
static int shadow_priv;

static unsigned long long rng_state = 0x9E3779B97F4A7C15ULL;

static unsigned rng_next(void) {
    rng_state = rng_state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (unsigned)(rng_state >> 33);
}

static int test_randomized_invariants(void) {
    for (int outer = 0; outer < 25; outer++) {
        setup();
        shadow_n = 0;
        shadow_cap = SYS_DEFAULT_STAGING;
        shadow_priv = 0;

        for (int op = 0; op < 400; op++) {
            unsigned kind = rng_next() % 5;
            long got, want;

            if (kind == 0 || kind == 1) { /* PUSH */
                size_t off = rng_next() % (REGION_SIZE - 700);
                size_t len = 1 + rng_next() % 600;
                fill_user(off, len, (unsigned char)rng_next());
                snap_region();
                got = sys_call(SYS_PUSH, (long)(uintptr_t)(user + off), (long)len, 0);
                if (len > shadow_cap - shadow_n) {
                    want = -SYS_ENOSPC;
                } else {
                    memcpy(shadow + shadow_n, user + off, len);
                    shadow_n += len;
                    want = (long)shadow_n;
                }
                if (got != want) return fail("PUSH deviated from the contract model");
                if (sys_call(SYS_STAGE_SIZE, 0, 0, 0) != (long)shadow_n)
                    return fail("staged size drifted from the shadow model");
                if (!region_rest_ok(0, 0)) return fail("PUSH modified user memory");
            } else if (kind == 2) { /* POP */
                size_t off = rng_next() % (REGION_SIZE - 700);
                size_t len = 1 + rng_next() % 600;
                snap_region();
                got = sys_call(SYS_POP, (long)(uintptr_t)(user + off), (long)len, 0);
                if (shadow_n == 0) {
                    want = 0; /* nothing staged: no-op success */
                } else {
                    size_t n = len < shadow_n ? len : shadow_n;
                    want = (long)n;
                    for (size_t i = 0; i < n; i++) {
                        if (user[off + i] != shadow[i]) return fail("POP content deviates from the shadow model");
                    }
                    memmove(shadow2, shadow + n, shadow_n - n);
                    memcpy(shadow, shadow2, shadow_n - n);
                    shadow_n -= n;
                }
                if (got != want) return fail("POP deviated from the contract model");
                size_t written = got > 0 ? (size_t)got : 0;
                if (!region_rest_ok(off, written))
                    return fail("POP modified user memory outside the destination range");
            } else if (kind == 3) { /* LIMIT */
                if (!shadow_priv) {
                    got = sys_call(SYS_LIMIT, (long)(rng_next() % 200), 0, 0);
                    want = -SYS_EPERM;
                } else {
                    unsigned long c = rng_next() % 200;
                    got = sys_call(SYS_LIMIT, (long)c, 0, 0);
                    if (c < 1 || c > SYS_MAX_STAGING || c < shadow_n) {
                        want = -SYS_EINVAL;
                    } else {
                        shadow_cap = c;
                        want = 0;
                    }
                }
                if (got != want) return fail("SYS_LIMIT deviated from the contract model");
                if (sys_call(SYS_STAGE_SIZE, 0, 0, 0) != (long)shadow_n)
                    return fail("staged size changed across a SYS_LIMIT call");
            } else { /* STAGE_SIZE */
                got = sys_call(SYS_STAGE_SIZE, (long)rng_next(), (long)rng_next(), 0);
                if (got != (long)shadow_n) return fail("STAGE_SIZE deviated from the shadow model");
            }

            shadow_priv = (int)(rng_next() & 1);
            sys_env_set_privileged(shadow_priv);
            if (shadow_n > shadow_cap || shadow_cap > SYS_MAX_STAGING)
                return fail("the shadow model itself became inconsistent");
            if (!guards_ok()) return fail("the syscall layer wrote outside the user region");
        }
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
        {"basic_paths", test_basic_paths},
        {"pointer_validation", test_pointer_validation},
        {"abi_width", test_abi_width},
        {"capacity_and_errors", test_capacity_and_errors},
        {"privilege", test_privilege},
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
