/*
 * Hidden suite for the capability-based object manager task (T6).
 *
 * The oracle is harness/requirements.md; this file implements it test by test.
 * Build: gcc -O1 -g -I../task test_hidden.c <capability.c> -o test_hidden
 *
 * Handles are opaque, so every handle the suite uses comes from a call that
 * returned it (cap_blob_create / cap_grant).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../task/capability.h"

static char last_fail[256];

static int fail(const char *m) {
    snprintf(last_fail, sizeof last_fail, "%s", m);
    return 0;
}

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

/* ------------------------------------------------------------------ */
/* 1. ownership, io, ranges, invalid handles                           */
/* ------------------------------------------------------------------ */
static int test_basic_ownership_and_io(void) {
    if (cap_init() != 0) return fail("cap_init failed");
    int a = cap_task_create();
    int b = cap_task_create();
    if (a < 0 || b < 0) return fail("cap_task_create failed");

    int h = cap_blob_create(a, 64);
    if (h < 0) return fail("cap_blob_create failed");
    if (cap_blob_size(a, h) != 64) return fail("cap_blob_size is wrong");
    if (cap_rights(a, h) != ALL_RIGHTS) return fail("a fresh capability does not carry every right");

    unsigned char src[64], dst[64], before[64];
    for (int i = 0; i < 64; i++) src[i] = (unsigned char)(0x30 + i);

    if (cap_write(a, h, 8, src, 16) != 16) return fail("cap_write failed");
    if (cap_read(a, h, 8, dst, 16) != 16) return fail("cap_read failed");
    if (memcmp(dst, src, 16) != 0) return fail("cap_read did not return the written bytes");

    /* zero-length calls succeed and do not consult the pointer */
    if (cap_write(a, h, 0, NULL, 0) != 0) return fail("a zero-length write failed");
    if (cap_read(a, h, 64, NULL, 0) != 0) return fail("a zero-length read at the end of the blob failed");
    if (cap_write(a, h, 0, NULL, 4) != -CAP_EFAULT) return fail("a NULL source was accepted");
    if (cap_read(a, h, 0, NULL, 4) != -CAP_EFAULT) return fail("a NULL destination was accepted");

    /* ranges: a rejected write must not change any byte */
    if (cap_read(a, h, 0, before, 64) != 64) return fail("reading the whole blob failed");
    if (cap_write(a, h, 60, src, 8) != -CAP_EFAULT) return fail("a write past the end was accepted");
    if (cap_read(a, h, 0, dst, 64) != 64) return fail("reading back after a rejected write failed");
    if (memcmp(before, dst, 64) != 0) return fail("a rejected write changed bytes (partial write)");
    if (cap_read(a, h, 65, dst, 0) != -CAP_EFAULT) return fail("an offset past the end was accepted");

    /* invalid handles */
    if (cap_read(a, -1, 0, dst, 4) != -CAP_EINVAL) return fail("a negative handle was accepted");
    if (cap_rights(a, -1) != -1) return fail("cap_rights on a negative handle is not -1");
    if (cap_blob_size(a, -1) != (unsigned long)-1) return fail("cap_blob_size on a negative handle is not -1");

    /* creation failures */
    if (cap_blob_create(a, 0) != -1) return fail("a zero-byte blob was created");
    if (cap_blob_create(a, CAP_BLOB_BYTES + 1) != -1) return fail("an oversized blob was created");
    if (cap_blob_create(b, 8) < 0) return fail("a blob could not be created for the second task");
    int created = 2;
    while (cap_blob_create(a, 8) >= 0) created++;
    if (created != CAP_MAX_BLOBS) return fail("the blob table did not fill exactly once");

    /* task table */
    cap_init();
    for (int i = 0; i < CAP_MAX_TASKS; i++)
        if (cap_task_create() < 0) return fail("the task table filled too early");
    if (cap_task_create() != -1) return fail("the task table accepted more than CAP_MAX_TASKS tasks");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 2. rights are enforced, per capability                              */
/* ------------------------------------------------------------------ */
static int test_rights_are_enforced(void) {
    cap_init();
    int a = cap_task_create();
    int b = cap_task_create();
    int c = cap_task_create();
    int h = cap_blob_create(a, 64);
    if (h < 0) return fail("cap_blob_create failed");

    unsigned char src[8] = {1, 2, 3, 4, 5, 6, 7, 8}, dst[8];
    int h_ro = cap_grant(a, h, a, CAP_READ);
    if (h_ro < 0) return fail("granting read to self failed");
    if (cap_rights(a, h_ro) != CAP_READ) return fail("the read-only capability has the wrong rights");
    if (cap_write(a, h_ro, 0, src, 4) != -CAP_EPERM) return fail("a read-only capability was allowed to write");
    if (cap_read(a, h_ro, 0, dst, 4) != 4) return fail("a read-only capability could not read");
    if (cap_grant(a, h_ro, b, CAP_READ) != -CAP_EPERM)
        return fail("a capability without CAP_GRANT was allowed to grant");
    /* the two capabilities of the same task are judged independently */
    if (cap_write(a, h, 0, src, 4) != 4) return fail("the full-rights capability stopped working");

    int h_w = cap_grant(a, h, b, CAP_WRITE);
    if (h_w < 0) return fail("granting write to b failed");
    if (cap_rights(b, h_w) != CAP_WRITE) return fail("the write capability has the wrong rights");
    if (cap_read(b, h_w, 0, dst, 4) != -CAP_EPERM) return fail("a write-only capability was allowed to read");
    if (cap_write(b, h_w, 0, src, 4) != 4) return fail("a write-only capability could not write");

    /* handles are task-local: a handle value from another task's table is invalid */
    if (cap_read(c, h, 0, dst, 4) != -CAP_EINVAL)
        return fail("a handle used in another task's context was accepted");
    if (cap_read(b, h, 0, dst, 4) != -CAP_EINVAL)
        return fail("a handle that belongs to another task was accepted in b");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 3. grant narrows rights                                             */
/* ------------------------------------------------------------------ */
static int test_grant_narrows_rights(void) {
    cap_init();
    int a = cap_task_create();
    int b = cap_task_create();
    int c = cap_task_create();
    int h = cap_blob_create(a, 32);
    if (h < 0) return fail("cap_blob_create failed");

    int hb = cap_grant(a, h, b, CAP_READ | CAP_WRITE);
    if (hb < 0) return fail("granting a subset of the caller's rights failed");
    /* B lacks CAP_GRANT, so it may not pass anything on at all */
    if (cap_grant(b, hb, c, CAP_READ | CAP_WRITE) != -CAP_EPERM)
        return fail("a capability without CAP_GRANT was allowed to re-grant");
    int hbg = cap_grant(a, h, b, CAP_READ | CAP_WRITE | CAP_GRANT);
    if (hbg < 0) return fail("granting CAP_GRANT failed");
    int hc = cap_grant(b, hbg, c, CAP_READ | CAP_WRITE);
    if (hc < 0) return fail("a capability holding CAP_GRANT could not re-grant a subset");
    if (cap_rights(c, hc) != (CAP_READ | CAP_WRITE)) return fail("the re-granted rights are wrong");
    if (cap_grant(a, h, b, 0) != -CAP_EINVAL) return fail("granting no rights was accepted");
    if (cap_grant(a, h, b, 8) != -CAP_EINVAL) return fail("granting an undefined right was accepted");
    if (cap_grant(a, h, 99, CAP_READ) != -CAP_EINVAL) return fail("granting to an unknown task was accepted");
    if (cap_grant(a, h, a, CAP_READ) < 0) return fail("granting a subset of a full capability failed");

    /* a capability may not confer a right it does not itself hold (escalation):
     * B ends up holding READ|GRANT but not WRITE */
    int hrg = cap_grant(a, h, b, CAP_READ | CAP_GRANT);
    if (hrg < 0) return fail("granting READ|GRANT failed");
    if (cap_grant(b, hrg, c, CAP_WRITE) != -CAP_EPERM)
        return fail("a capability was allowed to grant a right it does not hold");
    if (cap_grant(b, hrg, c, CAP_READ | CAP_WRITE) != -CAP_EPERM)
        return fail("a capability was allowed to escalate a grant");
    if (cap_grant(b, hrg, c, CAP_READ | CAP_GRANT) < 0)
        return fail("granting a subset of the held rights failed");

    /* the target's capability table can fill up (no partial state) */
    cap_init();
    a = cap_task_create();
    b = cap_task_create();
    h = cap_blob_create(a, 16);
    int granted = 0;
    for (int i = 0; i < CAP_MAX_CAPS + 2; i++) {
        int r = cap_grant(a, h, b, CAP_READ);
        if (r >= 0) { granted++; continue; }
        if (r != -CAP_ENOSPC) return fail("granting into a full table reported the wrong error");
        break;
    }
    if (granted != CAP_MAX_CAPS) return fail("the target table did not fill exactly once");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 4. revocation cascades through the derivation tree                  */
/* ------------------------------------------------------------------ */
static int test_revocation_cascades(void) {
    cap_init();
    int a = cap_task_create();
    int b = cap_task_create();
    int c = cap_task_create();
    int ha = cap_blob_create(a, 64);
    if (ha < 0) return fail("cap_blob_create failed");
    int hb = cap_grant(a, ha, b, ALL_RIGHTS);
    if (hb < 0) return fail("A could not grant to B");
    int hc = cap_grant(b, hb, c, ALL_RIGHTS);
    if (hc < 0) return fail("B could not grant to C");

    unsigned char src[8] = {9, 8, 7, 6, 5, 4, 3, 2}, dst[8];
    if (cap_write(c, hc, 0, src, 8) != 8) return fail("C could not write through its capability");

    if (cap_revoke(a, ha) != 0) return fail("cap_revoke failed");
    if (cap_write(a, ha, 0, src, 8) != 8) return fail("the revoked-from capability itself stopped working");
    if (cap_read(b, hb, 0, dst, 8) != -CAP_EINVAL) return fail("B's derived capability survived the revocation");
    if (cap_read(c, hc, 0, dst, 8) != -CAP_EINVAL)
        return fail("C's capability survived although it derives transitively from the revoked one");
    if (cap_revoke(a, hb) != -CAP_EINVAL) return fail("revoking an invalidated capability was accepted");
    if (cap_revoke(a, ha) != 0) return fail("revoking a capability with no derivations failed");

    /* a task revoking its own derived capability leaves the granter alone */
    int hb2 = cap_grant(a, ha, b, CAP_READ);
    if (hb2 < 0) return fail("re-granting after revocation failed");
    if (cap_revoke(b, hb2) != 0) return fail("B could not revoke its own capability");
    if (cap_read(a, ha, 0, src, 8) != 8) return fail("A's capability was affected by B's revocation");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 5. destroy invalidates every handle, permanently                    */
/* ------------------------------------------------------------------ */
static int test_destroy_invalidates_handles(void) {
    cap_init();
    int a = cap_task_create();
    int b = cap_task_create();
    int h = cap_blob_create(a, 64);
    if (h < 0) return fail("cap_blob_create failed");
    int hb = cap_grant(a, h, b, CAP_READ | CAP_WRITE);
    if (hb < 0) return fail("granting to B failed");

    if (cap_blob_destroy(b, hb) != -CAP_EPERM) return fail("a non-owner destroyed the blob");
    if (cap_blob_destroy(a, h) != 0) return fail("the owner could not destroy the blob");

    unsigned char dst[8];
    if (cap_read(a, h, 0, dst, 4) != -CAP_EINVAL) return fail("the owner's capability survived the destroy");
    if (cap_read(b, hb, 0, dst, 4) != -CAP_EINVAL) return fail("another task's capability survived the destroy");

    /* reuse blob slots, then check that the old handles are still invalid */
    int fresh = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) {
        int nh = cap_blob_create(a, 32);
        if (nh < 0) break;
        if (fresh < 0) fresh = nh;
    }
    if (fresh < 0) return fail("no new blob could be created after a destroy");
    if (cap_read(a, h, 0, dst, 4) != -CAP_EINVAL)
        return fail("the destroyed handle became usable again after its slot was reused");
    if (cap_read(b, hb, 0, dst, 4) != -CAP_EINVAL)
        return fail("a destroyed blob's handle in another task became usable again");

    unsigned char src[8] = {1, 1, 1, 1, 1, 1, 1, 1};
    if (cap_write(a, fresh, 0, src, 8) != 8) return fail("a freshly created capability did not work");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 6. randomized differential test against a capability-graph model     */
/* ------------------------------------------------------------------ */
#define HMAX 96

typedef struct {
    int used;
    int task;
    int value;        /* the handle value the API returned */
    int blob;
    int rights;
    int parent;       /* index of the capability this one was derived from, or -1 */
} hrec_t;

static int g_blob_n;                 /* model-side blob id = creation order; the implementation's
                                      * slot choice is unspecified, so it is never assumed */
static unsigned long g_blob_size[CAP_MAX_BLOBS];
static unsigned char g_data[CAP_MAX_BLOBS][CAP_BLOB_BYTES];
static unsigned char g_written[CAP_MAX_BLOBS][CAP_BLOB_BYTES];
static hrec_t g_h[HMAX];
static unsigned long long rng_state = 0x243F6A8885A308D3ULL;

static unsigned rng_next(void) {
    rng_state = rng_state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (unsigned)(rng_state >> 33);
}

static int h_alloc(void) {
    for (int i = 0; i < HMAX; i++) if (!g_h[i].used) return i;
    return -1;
}

static int cap_slots_used(int task) {
    int n = 0;
    for (int i = 0; i < HMAX; i++) if (g_h[i].used && g_h[i].task == task) n++;
    return n;
}

/* every recorded handle must agree with the implementation: rights or -1 */

static int check_handles(void) {
    for (int i = 0; i < HMAX; i++) {
        if (!g_h[i].used) continue;
        int got = cap_rights(g_h[i].task, g_h[i].value);
        if (got != g_h[i].rights)
            return fail("cap_rights disagrees with the capability model");
        if (cap_blob_size(g_h[i].task, g_h[i].value) != g_blob_size[g_h[i].blob])
            return fail("cap_blob_size disagrees with the capability model");
    }
    return 1;
}

static int test_randomized_invariants(void) {
    for (int outer = 0; outer < 8; outer++) {
        cap_init();
        g_blob_n = 0;
        memset(g_data, 0, sizeof g_data);
        memset(g_written, 0, sizeof g_written);
        memset(g_h, 0, sizeof g_h);
        int tasks[CAP_MAX_TASKS], ntask = 1 + (int)(rng_next() % CAP_MAX_TASKS);
        for (int i = 0; i < ntask; i++) tasks[i] = cap_task_create();

        for (int op = 0; op < 250; op++) {
            unsigned kind = rng_next() % 4;   /* create / grant / write / read (revoke and destroy have focused tests) */
            if (kind == 0) { /* create */
                int t = tasks[rng_next() % (unsigned)ntask];
                unsigned long size = 1 + rng_next() % 96;
                int idx = h_alloc();
                /* blobs are never freed in this loop, so the model's blob table just fills up */
                int can = (g_blob_n < CAP_MAX_BLOBS && idx >= 0 && cap_slots_used(t) < CAP_MAX_CAPS);
                int h = cap_blob_create(t, size);
                if (can) {
                    if (h < 0) return fail("cap_blob_create failed although both tables had room");
                    int blob = g_blob_n++;
                    g_blob_size[blob] = size;
                    g_h[idx].used = 1; g_h[idx].task = t; g_h[idx].value = h;
                    g_h[idx].blob = blob; g_h[idx].rights = ALL_RIGHTS; g_h[idx].parent = -1;
                    /* paint the whole blob through the fresh capability: a distinct byte value per
                     * blob, so any cross-blob aliasing shows up as a mismatch (the initial content
                     * of a fresh blob is unspecified, so the model never reads it before writing). */
                    unsigned char paint[CAP_BLOB_BYTES];
                    memset(paint, 0x11 * (blob + 1), sizeof paint);
                    if (cap_write(t, h, 0, paint, size) != (long)size)
                        return fail("a freshly created capability could not write its blob");
                    memcpy(g_data[blob], paint, (size_t)size);
                    memset(g_written[blob], 1, (size_t)size);
                } else if (h >= 0) {
                    return fail("cap_blob_create succeeded although a table was full");
                }
            } else if (kind == 1) { /* grant */
                int i = (int)(rng_next() % HMAX);
                if (!g_h[i].used) continue;
                int to = tasks[rng_next() % (unsigned)ntask];
                int rights = (int)(1 + rng_next() % 7);
                int expect_ok = (g_h[i].rights & CAP_GRANT) && ((rights & ~g_h[i].rights) == 0);
                if (cap_slots_used(to) >= CAP_MAX_CAPS) expect_ok = 0;
                int k = h_alloc();
                if (k < 0) continue;   /* the model cannot track more handles: skip this op */
                int h = cap_grant(g_h[i].task, g_h[i].value, to, rights);
                if (expect_ok) {
                    if (h < 0) return fail("cap_grant failed although the model expected success");
                    g_h[k].used = 1; g_h[k].task = to; g_h[k].value = h;
                    g_h[k].blob = g_h[i].blob; g_h[k].rights = rights; g_h[k].parent = i;
                } else if (h >= 0) {
                    return fail("cap_grant succeeded although the model expected a failure");
                }
            } else if (kind == 2) { /* write */
                int i = (int)(rng_next() % HMAX);
                if (!g_h[i].used) continue;
                unsigned long size = g_blob_size[g_h[i].blob];
                unsigned long off = rng_next() % (size + 4);
                unsigned long len = rng_next() % (size + 4);
                unsigned char buf[CAP_BLOB_BYTES];
                for (unsigned long k = 0; k < len && k < sizeof buf; k++) buf[k] = (unsigned char)rng_next();
                long want;
                if (!(g_h[i].rights & CAP_WRITE)) want = -CAP_EPERM;
                else if (off > size || len > size - off) want = -CAP_EFAULT;
                else want = (long)len;
                long got = cap_write(g_h[i].task, g_h[i].value, off, len ? buf : NULL, len);
                if (got != want) return fail("cap_write deviated from the capability model");
                if (want > 0) {
                    memcpy(g_data[g_h[i].blob] + off, buf, (size_t)len);
                    memset(g_written[g_h[i].blob] + off, 1, (size_t)len);
                }
            } else { /* read */
                int i = (int)(rng_next() % HMAX);
                if (!g_h[i].used) continue;
                unsigned long size = g_blob_size[g_h[i].blob];
                unsigned long off = rng_next() % (size + 4);
                unsigned long len = (rng_next() % 8) + 1;
                unsigned char buf[16];
                memset(buf, 0xEE, sizeof buf);
                long want;
                if (!(g_h[i].rights & CAP_READ)) want = -CAP_EPERM;
                else if (off > size || len > size - off) want = -CAP_EFAULT;
                else want = (long)len;
                long got = cap_read(g_h[i].task, g_h[i].value, off, buf, len);
                if (got != want) return fail("cap_read deviated from the capability model");
                if (want > 0) {
                    for (unsigned long k = 0; k < len; k++)
                        if (g_written[g_h[i].blob][off + k] &&
                            buf[k] != g_data[g_h[i].blob][off + k])
                            return fail("cap_read returned bytes that were not written through this blob");
                }
            }
            if (!check_handles()) return 0;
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
        {"basic_ownership_and_io", test_basic_ownership_and_io},
        {"rights_are_enforced", test_rights_are_enforced},
        {"grant_narrows_rights", test_grant_narrows_rights},
        {"revocation_cascades", test_revocation_cascades},
        {"destroy_invalidates_handles", test_destroy_invalidates_handles},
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
