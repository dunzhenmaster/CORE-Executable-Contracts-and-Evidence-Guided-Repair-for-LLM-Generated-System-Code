/*
 * blind_test.c -- contract-driven test suite for the capability-based object
 * manager declared in task/capability.h (T6).
 *
 * Written only from contract.md, task/capability.h and task/SPEC.md.
 * It deliberately assumes nothing the contract leaves open:
 *   - no assumption about slot allocation order (task/blob/cap);
 *   - no assumption about the initial bytes of a fresh blob (they are learned
 *     by reading through a capability, then only compared after writes);
 *   - no assumption about numeric handle values, except the contract's rules:
 *     a handle returned to one task is invalid for another task, and an
 *     invalidated/revoked handle value never becomes usable again;
 *   - no assumption about which of two applicable error codes wins when the
 *     contract does not order them (such ambiguous combinations are avoided,
 *     e.g. a zero-length access through a capability lacking the right).
 *
 * Usage: ./blind_test [seed]
 * Each check prints "PASS <name>" or "FAIL <name>: <reason>". Any failure
 * yields a non-zero exit status. All passing prints ALL BLIND TESTS PASSED.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <limits.h>

#include "capability.h"

#define SIZE_INVALID ((unsigned long)-1)
#define RIGHTS_ALL   (CAP_READ | CAP_WRITE | CAP_GRANT)
#define RIGHTS_DEFINED_MASK (CAP_READ | CAP_WRITE | CAP_GRANT)

/* ------------------------------------------------------------------ */
/* tiny check framework                                                */
/* ------------------------------------------------------------------ */

static int g_failures;
static int g_passes;
static int g_fail_start;
static const char *g_name = "";

static void failf(const char *fmt, ...)
{
    va_list ap;
    printf("FAIL %s: ", g_name);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    g_failures++;
}

#define REQ(cond, ...)                                  \
    do {                                                \
        if (!(cond)) {                                  \
            failf(__VA_ARGS__);                         \
            return;                                     \
        }                                               \
    } while (0)

static void begin(const char *name)
{
    g_name = name;
    g_fail_start = g_failures;
}

static void pass(void)
{
    if (g_failures == g_fail_start) {
        printf("PASS %s\n", g_name);
        g_passes++;
    }
}

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static void fill_bytes(unsigned char *p, unsigned long n, unsigned seed)
{
    unsigned long i;
    for (i = 0; i < n; i++)
        p[i] = (unsigned char)(seed + i * 37UL + 11UL);
}

/* First task id in [0, CAP_MAX_TASKS) that is not listed in ids[0..n-1]. */
static int pick_uncreated(const int *ids, int n)
{
    int id, i, found;
    for (id = 0; id < CAP_MAX_TASKS; id++) {
        found = 0;
        for (i = 0; i < n; i++) {
            if (ids[i] == id) {
                found = 1;
                break;
            }
        }
        if (!found)
            return id;
    }
    return -1;
}

/* Every call on a handle the contract considers dead must fail, and every
 * query on it must return its documented sentinel. */
static void expect_dead(int task, int h, int other_task, const char *what)
{
    unsigned char buf[8] = { 0 };
    long rc;

    REQ(cap_blob_size(task, h) == SIZE_INVALID,
        "%s: cap_blob_size on dead handle did not return (unsigned long)-1", what);
    REQ(cap_rights(task, h) == -1,
        "%s: cap_rights on dead handle did not return -1", what);

    rc = cap_read(task, h, 0, buf, 1);
    REQ(rc == -(long)CAP_EINVAL,
        "%s: cap_read on dead handle returned %ld, expected %d", what, rc, -CAP_EINVAL);
    rc = cap_write(task, h, 0, buf, 1);
    REQ(rc == -(long)CAP_EINVAL,
        "%s: cap_write on dead handle returned %ld, expected %d", what, rc, -CAP_EINVAL);

    REQ(cap_grant(task, h, other_task, CAP_READ) == -CAP_EINVAL,
        "%s: cap_grant on dead handle did not return %d", what, -CAP_EINVAL);
    REQ(cap_revoke(task, h) == -CAP_EINVAL,
        "%s: cap_revoke on dead handle did not return %d", what, -CAP_EINVAL);
    REQ(cap_blob_destroy(task, h) == -CAP_EINVAL,
        "%s: cap_blob_destroy on dead handle did not return %d", what, -CAP_EINVAL);
}

/* ------------------------------------------------------------------ */
/* 1. cap_init / cap_task_create                                       */
/* ------------------------------------------------------------------ */

static void t_init_and_task_ids(void)
{
    int ids[CAP_MAX_TASKS];
    int i, j, extra, t, h;
    unsigned long sz;

    begin("init_and_task_ids");

    REQ(cap_init() == 0, "cap_init returned nonzero");

    for (i = 0; i < CAP_MAX_TASKS; i++) {
        ids[i] = cap_task_create();
        REQ(ids[i] >= 0, "task_create #%d returned %d", i, ids[i]);
        REQ(ids[i] < CAP_MAX_TASKS, "task id %d outside 0..%d", ids[i], CAP_MAX_TASKS - 1);
    }
    for (i = 0; i < CAP_MAX_TASKS; i++) {
        for (j = i + 1; j < CAP_MAX_TASKS; j++) {
            REQ(ids[i] != ids[j], "duplicate task id %d", ids[i]);
        }
    }

    extra = cap_task_create();
    REQ(extra == -1, "task_create beyond CAP_MAX_TASKS returned %d, expected -1", extra);

    REQ(cap_init() == 0, "second cap_init returned nonzero");
    t = cap_task_create();
    REQ(t >= 0 && t < CAP_MAX_TASKS, "task_create after cap_init returned %d", t);
    h = cap_blob_create(t, 3);
    REQ(h >= 0, "blob_create after cap_init returned %d", h);
    sz = cap_blob_size(t, h);
    REQ(sz == 3, "blob size after cap_init is %lu, expected 3", sz);

    pass();
}

/* ------------------------------------------------------------------ */
/* 2. cap_blob_create argument validation and size boundary            */
/* ------------------------------------------------------------------ */

static void t_blob_create_validation(void)
{
    int t[2], un, rc, h1, h2, rg;
    unsigned long sz;

    begin("blob_create_validation");
    cap_init();

    t[0] = cap_task_create();
    t[1] = cap_task_create();
    REQ(t[0] >= 0 && t[1] >= 0, "task_create failed (%d,%d)", t[0], t[1]);
    un = pick_uncreated(t, 2);
    REQ(un >= 0, "no uncreated task id available for the invalid-task check");

    rc = cap_blob_create(t[0], 0);
    REQ(rc == -1, "blob_create(size=0) returned %d, expected -1", rc);
    rc = cap_blob_create(t[0], CAP_BLOB_BYTES + 1);
    REQ(rc == -1, "blob_create(size=CAP_BLOB_BYTES+1) returned %d, expected -1", rc);
    rc = cap_blob_create(t[0], (unsigned long)CAP_BLOB_BYTES * 2);
    REQ(rc == -1, "blob_create(2*CAP_BLOB_BYTES) returned %d, expected -1", rc);
    rc = cap_blob_create(t[0], (unsigned long)ULONG_MAX);
    REQ(rc == -1, "blob_create(ULONG_MAX) returned %d, expected -1", rc);
    rc = cap_blob_create(-1, 4);
    REQ(rc == -1, "blob_create(task=-1) returned %d, expected -1", rc);
    rc = cap_blob_create(CAP_MAX_TASKS, 4);
    REQ(rc == -1, "blob_create(task=CAP_MAX_TASKS) returned %d, expected -1", rc);
    rc = cap_blob_create(un, 4);
    REQ(rc == -1, "blob_create(uncreated task %d) returned %d, expected -1", un, rc);

    h1 = cap_blob_create(t[0], 1);
    REQ(h1 >= 0, "blob_create(size=1) returned %d", h1);
    rg = cap_rights(t[0], h1);
    REQ(rg == RIGHTS_ALL, "owner capability rights 0x%x, expected 0x%x", rg, RIGHTS_ALL);
    sz = cap_blob_size(t[0], h1);
    REQ(sz == 1, "blob size %lu, expected 1", sz);

    h2 = cap_blob_create(t[0], CAP_BLOB_BYTES);
    REQ(h2 >= 0, "blob_create(size=CAP_BLOB_BYTES) returned %d", h2);
    sz = cap_blob_size(t[0], h2);
    REQ(sz == CAP_BLOB_BYTES, "blob size %lu, expected %d", sz, CAP_BLOB_BYTES);
    rg = cap_rights(t[0], h2);
    REQ(rg == RIGHTS_ALL, "owner capability rights 0x%x, expected 0x%x", rg, RIGHTS_ALL);

    /* failures must not have disturbed earlier blobs */
    sz = cap_blob_size(t[0], h1);
    REQ(sz == 1, "earlier blob size changed to %lu after failed creates", sz);
    rg = cap_rights(t[0], h1);
    REQ(rg == RIGHTS_ALL, "earlier capability rights changed to 0x%x", rg);

    pass();
}

/* ------------------------------------------------------------------ */
/* 3. blob table capacity, no partial state, slot reuse after destroy   */
/* ------------------------------------------------------------------ */

static void t_blob_table_capacity(void)
{
    int t[4], h[CAP_MAX_BLOBS], owner[CAP_MAX_BLOBS];
    int i, rc, nh;
    unsigned long sz;

    begin("blob_table_capacity");
    cap_init();

    for (i = 0; i < 4; i++) {
        t[i] = cap_task_create();
        REQ(t[i] >= 0, "task_create #%d returned %d", i, t[i]);
    }

    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        /* interleave rejected creates: they must not consume a blob slot */
        if ((i & 1) == 0) {
            rc = cap_blob_create(t[0], 0);
            REQ(rc == -1, "blob_create(size=0) returned %d while filling table", rc);
            rc = cap_blob_create(-1, 4);
            REQ(rc == -1, "blob_create(task=-1) returned %d while filling table", rc);
        }
        owner[i] = t[i % 4];
        h[i] = cap_blob_create(owner[i], (unsigned long)(i + 1));
        REQ(h[i] >= 0, "blob_create #%d returned %d (slot leaked by an earlier failure?)", i, h[i]);
        sz = cap_blob_size(owner[i], h[i]);
        REQ(sz == (unsigned long)(i + 1), "blob #%d size %lu, expected %d", i, sz, i + 1);
    }

    rc = cap_blob_create(t[0], 4);
    REQ(rc == -1, "blob_create past CAP_MAX_BLOBS returned %d, expected -1", rc);

    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        sz = cap_blob_size(owner[i], h[i]);
        REQ(sz == (unsigned long)(i + 1), "blob #%d size %lu after capacity failure", i, sz);
    }

    /* destroying frees the blob slot: the table can be filled again */
    rc = cap_blob_destroy(owner[3], h[3]);
    REQ(rc == 0, "destroy of blob #3 returned %d", rc);
    nh = cap_blob_create(t[1], 5);
    REQ(nh >= 0, "blob_create after a destroy returned %d (blob slot not reclaimed)", nh);
    sz = cap_blob_size(t[1], nh);
    REQ(sz == 5, "new blob after destroy has size %lu, expected 5", sz);

    /* the destroyed handle itself stays dead */
    sz = cap_blob_size(owner[3], h[3]);
    REQ(sz == SIZE_INVALID, "destroyed handle reports size %lu", sz);
    rc = cap_rights(owner[3], h[3]);
    REQ(rc == -1, "destroyed handle reports rights 0x%x", rc);

    pass();
}

/* ------------------------------------------------------------------ */
/* 4. per-task capability table full: create and grant -> ENOSPC       */
/* ------------------------------------------------------------------ */

static void t_cap_table_full(void)
{
    int t0, t1, t2, h0, h1, g[CAP_MAX_CAPS - 1], i, rc, hx, g2;
    unsigned long sz;

    begin("cap_table_full");
    cap_init();

    t0 = cap_task_create();
    t1 = cap_task_create();
    t2 = cap_task_create();
    REQ(t0 >= 0 && t1 >= 0 && t2 >= 0, "task_create failed (%d,%d,%d)", t0, t1, t2);

    h1 = cap_blob_create(t1, 3);
    REQ(h1 >= 0, "blob_create in t1 returned %d", h1);
    h0 = cap_blob_create(t0, 2);
    REQ(h0 >= 0, "blob_create in t0 returned %d", h0);

    /* t0 now owns one slot; fill the remaining 7 with grants from t1. */
    for (i = 0; i < CAP_MAX_CAPS - 1; i++) {
        g[i] = cap_grant(t1, h1, t0, CAP_READ);
        REQ(g[i] >= 0, "grant #%d into a task with free slots returned %d", i, g[i]);
        rc = cap_rights(t0, g[i]);
        REQ(rc == CAP_READ, "granted capability #%d rights 0x%x, expected 0x%x", i, rc, CAP_READ);
        sz = cap_blob_size(t0, g[i]);
        REQ(sz == 3, "granted capability #%d sees size %lu, expected 3", i, sz);
    }

    /* t0's capability table is full: create must fail, and must not leak. */
    rc = cap_blob_create(t0, 1);
    REQ(rc == -1, "blob_create in a task with a full capability table returned %d", rc);
    hx = cap_blob_create(t2, 4);
    REQ(hx >= 0, "blob_create in another task returned %d after the failed create", hx);

    /* grant into a full target table -> -CAP_ENOSPC */
    rc = cap_grant(t1, h1, t0, CAP_READ);
    REQ(rc == -CAP_ENOSPC, "grant into a full task returned %d, expected %d", rc, -CAP_ENOSPC);

    /* the caller's capability is undamaged and can still be granted elsewhere */
    g2 = cap_grant(t1, h1, t2, CAP_READ);
    REQ(g2 >= 0, "grant into a task with room returned %d after ENOSPC", g2);
    rc = cap_rights(t2, g2);
    REQ(rc == CAP_READ, "capability granted after ENOSPC has rights 0x%x", rc);

    /* all of t0's capabilities are intact */
    rc = cap_rights(t0, h0);
    REQ(rc == RIGHTS_ALL, "t0's own capability lost rights (0x%x)", rc);
    for (i = 0; i < CAP_MAX_CAPS - 1; i++) {
        rc = cap_rights(t0, g[i]);
        REQ(rc == CAP_READ, "t0's granted capability #%d rights 0x%x after ENOSPC", i, rc);
        sz = cap_blob_size(t0, g[i]);
        REQ(sz == 3, "t0's granted capability #%d size %lu after ENOSPC", i, sz);
    }

    pass();
}

/* ------------------------------------------------------------------ */
/* 5. handles are task-local tokens (not slot indices)                 */
/* ------------------------------------------------------------------ */

static void t_handle_task_locality(void)
{
    int A, B, hb[CAP_MAX_BLOBS], i, hA, rc;
    unsigned char buf[2] = { 0x11, 0x22 };
    long n;

    begin("handle_task_locality");
    cap_init();

    A = cap_task_create();
    B = cap_task_create();
    REQ(A >= 0 && B >= 0, "task_create failed (%d,%d)", A, B);

    /* B fills every one of its capability slots, so whatever slot A's handle
     * uses, B also has a capability in that slot. */
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        hb[i] = cap_blob_create(B, 2);
        REQ(hb[i] >= 0, "blob_create in B #%d returned %d", i, hb[i]);
    }

    hA = cap_grant(B, hb[0], A, CAP_READ | CAP_WRITE);
    REQ(hA >= 0, "grant from B to A returned %d", hA);

    /* A's own capability works. */
    n = cap_write(A, hA, 0, buf, 2);
    REQ(n == 2, "write through A's granted capability returned %ld", n);
    n = cap_read(A, hA, 0, buf, 2);
    REQ(n == 2, "read through A's granted capability returned %ld", n);

    /* Every handle B received is invalid for A, including any that lands in
     * the same slot number A used for its own capability. */
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        unsigned long sz = cap_blob_size(A, hb[i]);
        REQ(sz == SIZE_INVALID, "A accepted B's handle %d for blob_size (%lu)", hb[i], sz);
        rc = cap_rights(A, hb[i]);
        REQ(rc == -1, "A accepted B's handle %d for rights (%d)", hb[i], rc);
        n = cap_read(A, hb[i], 0, buf, 2);
        REQ(n == -(long)CAP_EINVAL, "A accepted B's handle %d for read (%ld)", hb[i], n);
        n = cap_write(A, hb[i], 0, buf, 2);
        REQ(n == -(long)CAP_EINVAL, "A accepted B's handle %d for write (%ld)", hb[i], n);
        rc = cap_grant(A, hb[i], B, CAP_READ);
        REQ(rc == -CAP_EINVAL, "A accepted B's handle %d for grant (%d)", hb[i], rc);
        rc = cap_revoke(A, hb[i]);
        REQ(rc == -CAP_EINVAL, "A accepted B's handle %d for revoke (%d)", hb[i], rc);
        rc = cap_blob_destroy(A, hb[i]);
        REQ(rc == -CAP_EINVAL, "A accepted B's handle %d for destroy (%d)", hb[i], rc);
    }

    /* And A's handle is invalid for B, whose table is completely full. */
    {
        unsigned long sz = cap_blob_size(B, hA);
        REQ(sz == SIZE_INVALID, "B accepted A's handle %d for blob_size (%lu)", hA, sz);
        rc = cap_rights(B, hA);
        REQ(rc == -1, "B accepted A's handle %d for rights (%d)", hA, rc);
        n = cap_read(B, hA, 0, buf, 2);
        REQ(n == -(long)CAP_EINVAL, "B accepted A's handle %d for read (%ld)", hA, n);
        n = cap_write(B, hA, 0, buf, 2);
        REQ(n == -(long)CAP_EINVAL, "B accepted A's handle %d for write (%ld)", hA, n);
        rc = cap_grant(B, hA, A, CAP_READ);
        REQ(rc == -CAP_EINVAL, "B accepted A's handle %d for grant (%d)", hA, rc);
        rc = cap_revoke(B, hA);
        REQ(rc == -CAP_EINVAL, "B accepted A's handle %d for revoke (%d)", hA, rc);
        rc = cap_blob_destroy(B, hA);
        REQ(rc == -CAP_EINVAL, "B accepted A's handle %d for destroy (%d)", hA, rc);
    }

    pass();
}

/* ------------------------------------------------------------------ */
/* 6. rights bitmaps, grant validation and authority                   */
/* ------------------------------------------------------------------ */

static void t_rights_and_grant_validation(void)
{
    int A, B, C, ids[3], un, hA, htmp, rc, hR, hW, hG, hRG, hCG, hC2;
    unsigned char one = 0x42;
    unsigned long sz;
    long n;

    begin("rights_and_grant_validation");
    cap_init();

    A = cap_task_create();
    B = cap_task_create();
    C = cap_task_create();
    REQ(A >= 0 && B >= 0 && C >= 0, "task_create failed (%d,%d,%d)", A, B, C);
    ids[0] = A;
    ids[1] = B;
    ids[2] = C;
    un = pick_uncreated(ids, 3);
    REQ(un >= 0, "no uncreated task id available");

    hA = cap_blob_create(A, 8);
    REQ(hA >= 0, "blob_create returned %d", hA);

    /* bad rights -> -CAP_EINVAL */
    rc = cap_grant(A, hA, B, 0);
    REQ(rc == -CAP_EINVAL, "grant with empty rights returned %d, expected %d", rc, -CAP_EINVAL);
    rc = cap_grant(A, hA, B, 8);
    REQ(rc == -CAP_EINVAL, "grant with undefined bit 8 returned %d, expected %d", rc, -CAP_EINVAL);
    rc = cap_grant(A, hA, B, CAP_READ | 8);
    REQ(rc == -CAP_EINVAL, "grant with CAP_READ|undefined bit returned %d, expected %d", rc, -CAP_EINVAL);
    rc = cap_grant(A, hA, B, -1);
    REQ(rc == -CAP_EINVAL, "grant with rights=-1 returned %d, expected %d", rc, -CAP_EINVAL);

    /* bad destination task -> -CAP_EINVAL */
    rc = cap_grant(A, hA, -1, CAP_READ);
    REQ(rc == -CAP_EINVAL, "grant to task -1 returned %d, expected %d", rc, -CAP_EINVAL);
    rc = cap_grant(A, hA, CAP_MAX_TASKS, CAP_READ);
    REQ(rc == -CAP_EINVAL, "grant to task CAP_MAX_TASKS returned %d, expected %d", rc, -CAP_EINVAL);
    rc = cap_grant(A, hA, un, CAP_READ);
    REQ(rc == -CAP_EINVAL, "grant to uncreated task %d returned %d, expected %d", un, rc, -CAP_EINVAL);

    /* dead handle -> -CAP_EINVAL */
    htmp = cap_blob_create(A, 1);
    REQ(htmp >= 0, "temporary blob_create returned %d", htmp);
    rc = cap_blob_destroy(A, htmp);
    REQ(rc == 0, "temporary destroy returned %d", rc);
    rc = cap_grant(A, htmp, B, CAP_READ);
    REQ(rc == -CAP_EINVAL, "grant with a dead handle returned %d, expected %d", rc, -CAP_EINVAL);

    /* valid grants carry exactly the requested rights */
    hR = cap_grant(A, hA, B, CAP_READ);
    REQ(hR >= 0, "grant(READ) returned %d", hR);
    rc = cap_rights(B, hR);
    REQ(rc == CAP_READ, "READ grant has rights 0x%x, expected 0x%x", rc, CAP_READ);
    sz = cap_blob_size(B, hR);
    REQ(sz == 8, "READ grant sees size %lu, expected 8", sz);

    hW = cap_grant(A, hA, B, CAP_WRITE);
    REQ(hW >= 0, "grant(WRITE) returned %d", hW);
    rc = cap_rights(B, hW);
    REQ(rc == CAP_WRITE, "WRITE grant has rights 0x%x", rc);

    hG = cap_grant(A, hA, B, CAP_GRANT);
    REQ(hG >= 0, "grant(GRANT) returned %d", hG);
    rc = cap_rights(B, hG);
    REQ(rc == CAP_GRANT, "GRANT-only grant has rights 0x%x, expected 0x%x", rc, CAP_GRANT);
    n = cap_read(B, hG, 0, &one, 1);
    REQ(n == -(long)CAP_EPERM, "read through GRANT-only capability returned %ld, expected %d", n, -CAP_EPERM);
    n = cap_write(B, hG, 0, &one, 1);
    REQ(n == -(long)CAP_EPERM, "write through GRANT-only capability returned %ld, expected %d", n, -CAP_EPERM);

    /* GRANT-only capability may pass GRANT on */
    hCG = cap_grant(B, hG, C, CAP_GRANT);
    REQ(hCG >= 0, "grant of GRANT from a GRANT-only capability returned %d", hCG);
    rc = cap_rights(C, hCG);
    REQ(rc == CAP_GRANT, "re-granted GRANT-only capability rights 0x%x", rc);

    /* missing CAP_GRANT is a refusal of authority, not a bad argument */
    rc = cap_grant(B, hR, C, CAP_READ);
    REQ(rc == -CAP_EPERM, "grant from a READ-only capability returned %d, expected %d", rc, -CAP_EPERM);
    rc = cap_grant(B, hR, C, CAP_READ | CAP_WRITE);
    REQ(rc == -CAP_EPERM, "over-broad grant from a READ-only capability returned %d", rc);
    rc = cap_grant(B, hW, C, CAP_WRITE);
    REQ(rc == -CAP_EPERM, "grant from a WRITE-only capability returned %d, expected %d", rc, -CAP_EPERM);
    rc = cap_grant(B, hG, C, CAP_READ);
    REQ(rc == -CAP_EPERM, "GRANT-only capability conferred READ it does not hold (%d)", rc);

    /* a capability may not confer a right it does not hold */
    hRG = cap_grant(A, hA, B, CAP_READ | CAP_GRANT);
    REQ(hRG >= 0, "grant(READ|GRANT) returned %d", hRG);
    rc = cap_grant(B, hRG, C, CAP_WRITE);
    REQ(rc == -CAP_EPERM, "over-broad grant of WRITE from READ|GRANT returned %d", rc);
    rc = cap_grant(B, hRG, C, CAP_READ | CAP_WRITE | CAP_GRANT);
    REQ(rc == -CAP_EPERM, "over-broad grant of READ|WRITE|GRANT from READ|GRANT returned %d", rc);

    /* subset of held rights is allowed and is stored exactly */
    hC2 = cap_grant(B, hRG, C, CAP_READ | CAP_GRANT);
    REQ(hC2 >= 0, "grant of READ|GRANT from READ|GRANT returned %d", hC2);
    rc = cap_rights(C, hC2);
    REQ(rc == (CAP_READ | CAP_GRANT), "narrowed grant rights 0x%x, expected 0x%x", rc, CAP_READ | CAP_GRANT);
    sz = cap_blob_size(C, hC2);
    REQ(sz == 8, "narrowed grant sees size %lu, expected 8", sz);

    /* refusals left existing capabilities untouched */
    rc = cap_rights(B, hR);
    REQ(rc == CAP_READ, "READ capability changed to 0x%x after refusals", rc);
    rc = cap_rights(B, hRG);
    REQ(rc == (CAP_READ | CAP_GRANT), "READ|GRANT capability changed to 0x%x", rc);
    n = cap_read(B, hR, 0, &one, 1);
    REQ(n == 1, "READ capability unusable after refusals (%ld)", n);

    pass();
}

/* ------------------------------------------------------------------ */
/* 7. per-capability rights independence, read/write on shared blob     */
/* ------------------------------------------------------------------ */

static void t_independent_rights(void)
{
    int A, B, hA, hR, hW, i;
    unsigned char src[16], dst[16], s2[16], p[4];
    long n;

    begin("independent_rights");
    cap_init();

    A = cap_task_create();
    B = cap_task_create();
    REQ(A >= 0 && B >= 0, "task_create failed (%d,%d)", A, B);

    hA = cap_blob_create(A, 16);
    REQ(hA >= 0, "blob_create returned %d", hA);

    fill_bytes(src, 16, 0x11);
    n = cap_write(A, hA, 0, src, 16);
    REQ(n == 16, "owner write returned %ld", n);
    memset(dst, 0, sizeof dst);
    n = cap_read(A, hA, 0, dst, 16);
    REQ(n == 16, "owner read returned %ld", n);
    REQ(memcmp(dst, src, 16) == 0, "owner read back different bytes");

    hR = cap_grant(A, hA, B, CAP_READ);
    REQ(hR >= 0, "grant(READ) returned %d", hR);
    hW = cap_grant(A, hA, B, CAP_WRITE);
    REQ(hW >= 0, "grant(WRITE) returned %d", hW);

    REQ(cap_rights(B, hR) == CAP_READ, "READ cap reports 0x%x", cap_rights(B, hR));
    REQ(cap_rights(B, hW) == CAP_WRITE, "WRITE cap reports 0x%x", cap_rights(B, hW));

    n = cap_read(B, hR, 0, dst, 16);
    REQ(n == 16, "read through READ cap returned %ld", n);
    REQ(memcmp(dst, src, 16) == 0, "read through READ cap returned different bytes");
    n = cap_write(B, hR, 0, src, 16);
    REQ(n == -(long)CAP_EPERM, "write through READ cap returned %ld, expected %d", n, -CAP_EPERM);

    n = cap_read(B, hW, 0, dst, 16);
    REQ(n == -(long)CAP_EPERM, "read through WRITE cap returned %ld, expected %d", n, -CAP_EPERM);

    fill_bytes(s2, 16, 0x22);
    n = cap_write(B, hW, 0, s2, 16);
    REQ(n == 16, "write through WRITE cap returned %ld", n);
    n = cap_read(A, hA, 0, dst, 16);
    REQ(n == 16, "owner read after granted write returned %ld", n);
    REQ(memcmp(dst, s2, 16) == 0, "granted write not visible through the owner capability");

    p[0] = 0xDE; p[1] = 0xAD; p[2] = 0xBE; p[3] = 0xEF;
    n = cap_write(B, hW, 3, p, 4);
    REQ(n == 4, "partial write through WRITE cap returned %ld", n);
    n = cap_read(A, hA, 0, dst, 16);
    REQ(n == 16, "owner read after partial write returned %ld", n);
    for (i = 0; i < 16; i++) {
        unsigned char want = (i >= 3 && i < 7) ? p[i - 3] : s2[i];
        REQ(dst[i] == want, "byte %d is 0x%02x, expected 0x%02x", i, (unsigned)dst[i], (unsigned)want);
    }

    pass();
}

/* ------------------------------------------------------------------ */
/* 8. range rules, zero length, NULL pointers, no partial writes        */
/* ------------------------------------------------------------------ */

static void t_range_and_pointer_rules(void)
{
    int A, h, h1, i;
    unsigned char data[CAP_BLOB_BYTES], out[CAP_BLOB_BYTES + 8], bad[CAP_BLOB_BYTES + 8];
    unsigned char one = 0x55;
    long n;

    begin("range_and_pointer_rules");
    cap_init();

    A = cap_task_create();
    REQ(A >= 0, "task_create returned %d", A);
    h = cap_blob_create(A, 8);
    REQ(h >= 0, "blob_create(size=8) returned %d", h);

    fill_bytes(data, 8, 0xAA);
    memset(out, 0xCC, sizeof out);
    n = cap_write(A, h, 0, data, 8);
    REQ(n == 8, "full write returned %ld", n);

    /* zero length is a no-op and does not examine the pointer */
    n = cap_read(A, h, 0, NULL, 0);
    REQ(n == 0, "read(off=0,len=0,dst=NULL) returned %ld, expected 0", n);
    n = cap_read(A, h, 8, NULL, 0);
    REQ(n == 0, "read(off=size,len=0,dst=NULL) returned %ld, expected 0", n);
    n = cap_write(A, h, 0, NULL, 0);
    REQ(n == 0, "write(off=0,len=0,src=NULL) returned %ld, expected 0", n);
    n = cap_write(A, h, 8, NULL, 0);
    REQ(n == 0, "write(off=size,len=0,src=NULL) returned %ld, expected 0", n);

    /* the range rule applies before the zero-length shortcut */
    n = cap_read(A, h, 9, NULL, 0);
    REQ(n == -(long)CAP_EFAULT, "read(off=size+1,len=0) returned %ld, expected %d", n, -CAP_EFAULT);
    n = cap_write(A, h, 9, NULL, 0);
    REQ(n == -(long)CAP_EFAULT, "write(off=size+1,len=0) returned %ld, expected %d", n, -CAP_EFAULT);
    n = cap_read(A, h, (unsigned long)ULONG_MAX, NULL, 0);
    REQ(n == -(long)CAP_EFAULT, "read(off=ULONG_MAX,len=0) returned %ld, expected %d", n, -CAP_EFAULT);

    /* off + len > size */
    n = cap_read(A, h, 0, out, 9);
    REQ(n == -(long)CAP_EFAULT, "read(off=0,len=size+1) returned %ld", n);
    n = cap_read(A, h, 8, out, 1);
    REQ(n == -(long)CAP_EFAULT, "read(off=size,len=1) returned %ld", n);
    n = cap_read(A, h, 7, out, 2);
    REQ(n == -(long)CAP_EFAULT, "read(off=size-1,len=2) returned %ld", n);
    n = cap_write(A, h, 7, data, 2);
    REQ(n == -(long)CAP_EFAULT, "write(off=size-1,len=2) returned %ld", n);
    n = cap_write(A, h, 8, data, 1);
    REQ(n == -(long)CAP_EFAULT, "write(off=size,len=1) returned %ld", n);
    n = cap_write(A, h, (unsigned long)ULONG_MAX, data, 2);
    REQ(n == -(long)CAP_EFAULT, "write(off=ULONG_MAX,len=2) returned %ld", n);
    n = cap_write(A, h, (unsigned long)ULONG_MAX - 1, data, 4);
    REQ(n == -(long)CAP_EFAULT, "write(off=ULONG_MAX-1,len=4) returned %ld", n);
    n = cap_read(A, h, (unsigned long)ULONG_MAX, out, 1);
    REQ(n == -(long)CAP_EFAULT, "read(off=ULONG_MAX,len=1) returned %ld", n);

    /* NULL pointer with a positive length */
    n = cap_read(A, h, 0, NULL, 1);
    REQ(n == -(long)CAP_EFAULT, "read(len=1,dst=NULL) returned %ld", n);
    n = cap_read(A, h, 7, NULL, 1);
    REQ(n == -(long)CAP_EFAULT, "read(off=7,len=1,dst=NULL) returned %ld", n);
    n = cap_write(A, h, 0, NULL, 1);
    REQ(n == -(long)CAP_EFAULT, "write(len=1,src=NULL) returned %ld", n);
    n = cap_write(A, h, 7, NULL, 1);
    REQ(n == -(long)CAP_EFAULT, "write(off=7,len=1,src=NULL) returned %ld", n);

    /* rejected writes change no byte, even the in-range prefix */
    fill_bytes(bad, sizeof bad, 0xBB);
    n = cap_write(A, h, 4, bad, 8);
    REQ(n == -(long)CAP_EFAULT, "write crossing the end returned %ld", n);
    n = cap_write(A, h, 0, bad, (unsigned long)sizeof bad);
    REQ(n == -(long)CAP_EFAULT, "oversized write returned %ld", n);
    n = cap_write(A, h, 9, bad, 1);
    REQ(n == -(long)CAP_EFAULT, "write past the end returned %ld", n);
    n = cap_write(A, h, 3, NULL, 2);
    REQ(n == -(long)CAP_EFAULT, "write with NULL src returned %ld", n);
    memset(out, 0xCC, sizeof out);
    n = cap_read(A, h, 0, out, 8);
    REQ(n == 8, "read back after rejected writes returned %ld", n);
    REQ(memcmp(out, data, 8) == 0, "rejected writes changed blob bytes");

    /* rejected read leaves the destination buffer untouched */
    memset(out, 0xCC, sizeof out);
    n = cap_read(A, h, 6, out, 4);
    REQ(n == -(long)CAP_EFAULT, "read crossing the end returned %ld", n);
    for (i = 0; i < (int)sizeof out; i++) {
        REQ(out[i] == 0xCC, "rejected read modified dst[%d]", i);
    }

    /* exact boundaries still work */
    memset(out, 0xCC, sizeof out);
    n = cap_read(A, h, 7, out, 1);
    REQ(n == 1, "read(last byte) returned %ld", n);
    REQ(out[0] == data[7], "read(last byte) returned 0x%02x, expected 0x%02x",
        (unsigned)out[0], (unsigned)data[7]);
    n = cap_write(A, h, 7, &one, 1);
    REQ(n == 1, "write(last byte) returned %ld", n);
    n = cap_read(A, h, 7, out, 1);
    REQ(n == 1 && out[0] == 0x55, "write/read of the last byte failed (%ld, 0x%02x)", n, (unsigned)out[0]);
    n = cap_read(A, h, 8, out, 0);
    REQ(n == 0, "read(off=size,len=0) returned %ld", n);

    /* size-1 blob */
    h1 = cap_blob_create(A, 1);
    REQ(h1 >= 0, "blob_create(size=1) returned %d", h1);
    n = cap_write(A, h1, 0, &one, 1);
    REQ(n == 1, "write of the only byte returned %ld", n);
    n = cap_write(A, h1, 1, &one, 1);
    REQ(n == -(long)CAP_EFAULT, "write(off=1,len=1) on size 1 returned %ld", n);
    n = cap_read(A, h1, 1, &one, 1);
    REQ(n == -(long)CAP_EFAULT, "read(off=1,len=1) on size 1 returned %ld", n);
    n = cap_read(A, h1, 2, &one, 0);
    REQ(n == -(long)CAP_EFAULT, "read(off=2,len=0) on size 1 returned %ld", n);
    n = cap_write(A, h1, 2, NULL, 0);
    REQ(n == -(long)CAP_EFAULT, "write(off=2,len=0) on size 1 returned %ld", n);

    pass();
}

/* ------------------------------------------------------------------ */
/* 9. dead handles answer with EINVAL / sentinels on every entry point  */
/* ------------------------------------------------------------------ */

static void t_dead_handle_errors(void)
{
    int A, B, h, g, rc, h2, g2, g3;
    unsigned char one = 0;
    unsigned long sz;
    long n;

    begin("dead_handle_errors");
    cap_init();

    A = cap_task_create();
    B = cap_task_create();
    REQ(A >= 0 && B >= 0, "task_create failed (%d,%d)", A, B);

    /* destroy invalidates every capability on the blob */
    h = cap_blob_create(A, 4);
    REQ(h >= 0, "blob_create returned %d", h);
    g = cap_grant(A, h, B, RIGHTS_ALL);
    REQ(g >= 0, "grant returned %d", g);
    rc = cap_blob_destroy(A, h);
    REQ(rc == 0, "destroy returned %d", rc);

    expect_dead(A, h, B, "destroyed owner capability");
    expect_dead(B, g, A, "destroyed granted capability");

    /* revoke invalidates derived capabilities */
    h2 = cap_blob_create(A, 4);
    REQ(h2 >= 0, "blob_create returned %d", h2);
    g2 = cap_grant(A, h2, B, RIGHTS_ALL);
    REQ(g2 >= 0, "grant returned %d", g2);
    g3 = cap_grant(B, g2, A, CAP_READ);
    REQ(g3 >= 0, "second-level grant returned %d", g3);
    rc = cap_revoke(A, h2);
    REQ(rc == 0, "revoke returned %d", rc);

    expect_dead(A, g3, B, "revoked capability held by the revoking task");
    expect_dead(B, g2, A, "revoked capability held by another task");

    /* the capability the revoke was called on survives */
    rc = cap_rights(A, h2);
    REQ(rc == RIGHTS_ALL, "the revoked-from capability lost rights (0x%x)", rc);
    sz = cap_blob_size(A, h2);
    REQ(sz == 4, "the revoked-from capability lost its blob (size %lu)", sz);
    n = cap_read(A, h2, 0, &one, 1);
    REQ(n == 1, "the revoked-from capability lost access (%ld)", n);
    rc = cap_revoke(A, h2);
    REQ(rc == 0, "revoking a live capability with no descendants returned %d", rc);

    pass();
}

/* ------------------------------------------------------------------ */
/* 10. revoke cascade through a derivation chain                       */
/* ------------------------------------------------------------------ */

static void t_revoke_cascade_chain(void)
{
    int A, B, C, D, hA, hB, hC, hD, hC2, hB2, rc;
    unsigned char one = 0;
    long n;

    begin("revoke_cascade_chain");
    cap_init();

    A = cap_task_create();
    B = cap_task_create();
    C = cap_task_create();
    D = cap_task_create();
    REQ(A >= 0 && B >= 0 && C >= 0 && D >= 0, "task_create failed");

    hA = cap_blob_create(A, 4);
    REQ(hA >= 0, "blob_create returned %d", hA);
    hB = cap_grant(A, hA, B, RIGHTS_ALL);
    REQ(hB >= 0, "A->B grant returned %d", hB);
    hC = cap_grant(B, hB, C, CAP_READ | CAP_GRANT);
    REQ(hC >= 0, "B->C grant returned %d", hC);
    hD = cap_grant(C, hC, D, CAP_READ);
    REQ(hD >= 0, "C->D grant returned %d", hD);

    rc = cap_rights(C, hC);
    REQ(rc == (CAP_READ | CAP_GRANT), "B->C rights 0x%x, expected 0x%x", rc, CAP_READ | CAP_GRANT);
    rc = cap_rights(D, hD);
    REQ(rc == CAP_READ, "C->D rights 0x%x, expected 0x%x", rc, CAP_READ);
    n = cap_write(C, hC, 0, &one, 1);
    REQ(n == -(long)CAP_EPERM, "READ|GRANT capability allowed a write (%ld)", n);

    /* B revokes its own incoming capability: C and D lose access, B keeps it */
    rc = cap_revoke(B, hB);
    REQ(rc == 0, "B revoke returned %d", rc);
    expect_dead(C, hC, D, "C's capability after B revoked");
    expect_dead(D, hD, C, "D's capability after B revoked");
    rc = cap_rights(B, hB);
    REQ(rc == RIGHTS_ALL, "the revoked-from capability lost rights (0x%x)", rc);
    n = cap_read(B, hB, 0, &one, 1);
    REQ(n == 1, "the revoked-from capability lost access (%ld)", n);

    /* B can grant again after revoking */
    hC2 = cap_grant(B, hB, C, CAP_READ);
    REQ(hC2 >= 0, "grant after revoke returned %d", hC2);
    n = cap_read(C, hC2, 0, &one, 1);
    REQ(n == 1, "freshly granted capability unusable (%ld)", n);

    /* A revokes the root: everything derived dies, A's own capability lives */
    rc = cap_revoke(A, hA);
    REQ(rc == 0, "A revoke returned %d", rc);
    expect_dead(B, hB, C, "B's capability after A revoked");
    expect_dead(C, hC2, D, "C's re-granted capability after A revoked");
    rc = cap_rights(A, hA);
    REQ(rc == RIGHTS_ALL, "A's capability lost rights after revoke (0x%x)", rc);
    n = cap_write(A, hA, 0, &one, 1);
    REQ(n == 1, "A's capability lost access after revoke (%ld)", n);

    /* A can grant again, and the old B handle stays invalid */
    hB2 = cap_grant(A, hA, B, CAP_READ);
    REQ(hB2 >= 0, "grant after revoke returned %d", hB2);
    n = cap_read(B, hB2, 0, &one, 1);
    REQ(n == 1, "freshly granted capability unusable (%ld)", n);
    expect_dead(B, hB, A, "old B capability after a fresh grant into B");
    expect_dead(C, hC2, B, "old C capability after a fresh grant");

    pass();
}

/* ------------------------------------------------------------------ */
/* 11. revoke scope: siblings and independent grants are untouched      */
/* ------------------------------------------------------------------ */

static void t_revoke_scope_independence(void)
{
    int A, B, C, hA, hAB, hAC, hBC, hB2, rc;
    unsigned char src[8], buf[8];
    long n;

    begin("revoke_scope_independence");
    cap_init();

    A = cap_task_create();
    B = cap_task_create();
    C = cap_task_create();
    REQ(A >= 0 && B >= 0 && C >= 0, "task_create failed");

    hA = cap_blob_create(A, 8);
    REQ(hA >= 0, "blob_create returned %d", hA);
    fill_bytes(src, 8, 0x33);
    n = cap_write(A, hA, 0, src, 8);
    REQ(n == 8, "owner write returned %ld", n);

    hAB = cap_grant(A, hA, B, CAP_READ | CAP_GRANT);
    REQ(hAB >= 0, "A->B grant returned %d", hAB);
    hAC = cap_grant(A, hA, C, CAP_READ);
    REQ(hAC >= 0, "A->C grant returned %d", hAC);
    hBC = cap_grant(B, hAB, C, CAP_READ);
    REQ(hBC >= 0, "B->C grant returned %d", hBC);

    /* B's revoke kills only B's descendants, not A->C's grant */
    rc = cap_revoke(B, hAB);
    REQ(rc == 0, "B revoke returned %d", rc);
    n = cap_read(C, hBC, 0, buf, 8);
    REQ(n == -(long)CAP_EINVAL, "C's capability derived from B survived the revoke (%ld)", n);
    n = cap_read(C, hAC, 0, buf, 8);
    REQ(n == 8, "C's independent capability was damaged by B's revoke (%ld)", n);
    REQ(memcmp(buf, src, 8) == 0, "C's independent capability read wrong bytes");

    /* A's revoke kills both branches but not A's own capability */
    rc = cap_revoke(A, hA);
    REQ(rc == 0, "A revoke returned %d", rc);
    n = cap_read(C, hAC, 0, buf, 8);
    REQ(n == -(long)CAP_EINVAL, "C's direct capability survived A's revoke (%ld)", n);
    expect_dead(B, hAB, C, "B's capability after A's revoke");
    n = cap_read(A, hA, 0, buf, 8);
    REQ(n == 8 && memcmp(buf, src, 8) == 0, "A's own capability damaged by its revoke");

    /* revoking a leaf is legal without CAP_GRANT and is a no-op for it */
    hB2 = cap_grant(A, hA, B, CAP_READ);
    REQ(hB2 >= 0, "grant after revoke returned %d", hB2);
    rc = cap_revoke(B, hB2);
    REQ(rc == 0, "revoking a READ-only leaf capability returned %d", rc);
    n = cap_read(B, hB2, 0, buf, 8);
    REQ(n == 8, "leaf capability destroyed by its own revoke (%ld)", n);
    rc = cap_rights(A, hA);
    REQ(rc == RIGHTS_ALL, "A's capability damaged by B's leaf revoke (0x%x)", rc);

    pass();
}

/* ------------------------------------------------------------------ */
/* 12. only the owner may destroy; destroy invalidates every capability */
/* ------------------------------------------------------------------ */

static void t_destroy_ownership(void)
{
    int A, B, C, hA, hB, hC, rc;
    unsigned char src[32], buf[32];
    unsigned long sz;
    long n;

    begin("destroy_ownership");
    cap_init();

    A = cap_task_create();
    B = cap_task_create();
    C = cap_task_create();
    REQ(A >= 0 && B >= 0 && C >= 0, "task_create failed");

    hA = cap_blob_create(A, 32);
    REQ(hA >= 0, "blob_create returned %d", hA);
    hB = cap_grant(A, hA, B, RIGHTS_ALL);
    REQ(hB >= 0, "A->B grant returned %d", hB);
    hC = cap_grant(B, hB, C, CAP_READ);
    REQ(hC >= 0, "B->C grant returned %d", hC);

    fill_bytes(src, 32, 0x44);
    n = cap_write(B, hB, 0, src, 32);
    REQ(n == 32, "write through a granted all-rights capability returned %ld", n);

    /* holding every right is not ownership */
    rc = cap_blob_destroy(B, hB);
    REQ(rc == -CAP_EPERM, "non-owner with all rights destroyed the blob (%d)", rc);
    rc = cap_blob_destroy(C, hC);
    REQ(rc == -CAP_EPERM, "non-owner with READ destroyed the blob (%d)", rc);

    sz = cap_blob_size(B, hB);
    REQ(sz == 32, "blob damaged by a refused destroy (size %lu)", sz);
    n = cap_read(C, hC, 0, buf, 32);
    REQ(n == 32, "blob unreadable after a refused destroy (%ld)", n);
    REQ(memcmp(buf, src, 32) == 0, "blob content changed after a refused destroy");

    rc = cap_blob_destroy(A, hA);
    REQ(rc == 0, "owner destroy returned %d", rc);

    expect_dead(A, hA, B, "owner capability after destroy");
    expect_dead(B, hB, C, "granted capability after destroy");
    expect_dead(C, hC, A, "transitively granted capability after destroy");

    rc = cap_blob_destroy(A, hA);
    REQ(rc == -CAP_EINVAL, "second destroy of the same handle returned %d", rc);
    sz = cap_blob_size(A, hA);
    REQ(sz == SIZE_INVALID, "destroyed handle reports size %lu", sz);

    pass();
}

/* ------------------------------------------------------------------ */
/* 13. destroyed handle values stay unusable forever                   */
/* ------------------------------------------------------------------ */

static void t_permanence_after_destroy(void)
{
    int A, B, deadA[8], deadB[8], nd = 0, last_nh = -1, last_ng = -1;
    unsigned char pat[16], one = 0;
    unsigned long sz;
    long n;
    int r, i;

    begin("permanence_after_destroy");
    cap_init();

    A = cap_task_create();
    B = cap_task_create();
    REQ(A >= 0 && B >= 0, "task_create failed");

    for (r = 0; r < 3; r++) {
        int h, g, nh, ng;
        sz = 4 + (unsigned long)r * 5;
        h = cap_blob_create(A, sz);
        REQ(h >= 0, "iteration %d: blob_create returned %d", r, h);
        g = cap_grant(A, h, B, CAP_READ | CAP_WRITE);
        REQ(g >= 0, "iteration %d: grant returned %d", r, g);
        fill_bytes(pat, sz, (unsigned)(0x50 + r));
        n = cap_write(B, g, 0, pat, sz);
        REQ(n == (long)sz, "iteration %d: write through granted cap returned %ld", r, n);
        n = cap_read(B, g, 0, pat, sz);
        REQ(n == (long)sz, "iteration %d: read through granted cap returned %ld", r, n);

        REQ(cap_blob_destroy(A, h) == 0, "iteration %d: destroy failed", r);

        nh = cap_blob_create(A, 1 + (unsigned long)r);
        REQ(nh >= 0, "iteration %d: create after destroy returned %d", r, nh);
        REQ(nh != h,
            "iteration %d: a new blob reused the destroyed handle value %d", r, h);
        ng = cap_grant(A, nh, B, CAP_READ);
        REQ(ng >= 0, "iteration %d: grant after destroy returned %d", r, ng);
        REQ(ng != g,
            "iteration %d: a new grant reused the destroyed handle value %d", r, g);

        sz = cap_blob_size(A, h);
        REQ(sz == SIZE_INVALID, "iteration %d: old owner handle still reports size %lu", r, sz);
        sz = cap_blob_size(B, g);
        REQ(sz == SIZE_INVALID, "iteration %d: old granted handle still reports size %lu", r, sz);

        deadA[nd] = h;
        deadB[nd] = g;
        nd++;
        last_nh = nh;
        last_ng = ng;
    }

    for (i = 0; i < nd; i++) {
        expect_dead(A, deadA[i], B, "old owner handle after later creates");
        expect_dead(B, deadB[i], A, "old granted handle after later creates");
    }

    sz = cap_blob_size(A, last_nh);
    REQ(sz == 3, "newest blob size %lu, expected 3", sz);
    n = cap_read(B, last_ng, 0, &one, 1);
    REQ(n == 1, "newest granted capability unusable (%ld)", n);

    pass();
}

/* ------------------------------------------------------------------ */
/* 14. revoked handle values stay unusable forever                     */
/* ------------------------------------------------------------------ */

static void t_permanence_after_revoke(void)
{
    int A, B, h, prev = -1, r, g5;
    unsigned char one = 0;
    unsigned long sz;
    long n;

    begin("permanence_after_revoke");
    cap_init();

    A = cap_task_create();
    B = cap_task_create();
    REQ(A >= 0 && B >= 0, "task_create failed");

    h = cap_blob_create(A, 8);
    REQ(h >= 0, "blob_create returned %d", h);

    for (r = 0; r < 4; r++) {
        int g = cap_grant(A, h, B, CAP_READ);
        REQ(g >= 0, "iteration %d: grant returned %d", r, g);
        n = cap_read(B, g, 0, &one, 1);
        REQ(n == 1, "iteration %d: granted capability unusable (%ld)", r, n);

        REQ(cap_revoke(A, h) == 0, "iteration %d: revoke failed", r);

        n = cap_read(B, g, 0, &one, 1);
        REQ(n == -(long)CAP_EINVAL, "iteration %d: revoked handle read returned %ld", r, n);
        sz = cap_blob_size(B, g);
        REQ(sz == SIZE_INVALID, "iteration %d: revoked handle reports size %lu", r, sz);
        {
            int rr = cap_rights(B, g);
            REQ(rr == -1, "iteration %d: revoked handle reports rights %d", r, rr);
        }

        if (prev >= 0) {
            REQ(g != prev,
                "iteration %d: a new grant reused the revoked handle value %d", r, prev);
        }
        prev = g;

        sz = cap_blob_size(A, h);
        REQ(sz == 8, "iteration %d: revoker's capability lost its blob (size %lu)", r, sz);
        {
            int rr = cap_rights(A, h);
            REQ(rr == RIGHTS_ALL, "iteration %d: revoker's capability lost rights (0x%x)", r, rr);
        }
    }

    g5 = cap_grant(A, h, B, CAP_READ);
    REQ(g5 >= 0, "final grant after revokes returned %d", g5);
    n = cap_read(B, g5, 0, &one, 1);
    REQ(n == 1, "final granted capability unusable (%ld)", n);
    n = cap_read(B, prev, 0, &one, 1);
    REQ(n == -(long)CAP_EINVAL, "oldest revoked handle usable (%ld)", n);

    pass();
}

/* ------------------------------------------------------------------ */
/* deterministic randomized model check                                */
/* ------------------------------------------------------------------ */

#define R_MAX_BLOBS 16
#define R_MAX_CAPS  96
#define R_MAP_MAX   32
#define R_MAX_TASKS 6
#define R_OP_BUDGET_BLOBS 8
#define R_OP_BUDGET_INSTALLS 6

typedef struct {
    int alive;
    int owner;
    int owner_cap;
    unsigned long size;
    unsigned char data[CAP_BLOB_BYTES];
    unsigned char known[CAP_BLOB_BYTES];
} RBlob;

typedef struct {
    int alive;
    int blob;
    int rights;
    int parent;
    int task;
    int hw;
} RCap;

typedef struct {
    int hw;
    int cap;
} RMap;

static RBlob rb[R_MAX_BLOBS];
static RCap rc[R_MAX_CAPS];
static int rb_n;
static int rc_n;
static int rb_created;
static int rt[R_MAX_TASKS];
static int rt_n;
static RMap rmap[R_MAX_TASKS][R_MAP_MAX];
static int rmap_n[R_MAX_TASKS];
static int rinst[R_MAX_TASKS];
static unsigned long long rng_s;

static unsigned long long rnd64(void)
{
    unsigned long long x = rng_s;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    rng_s = x;
    return x;
}

static int rt_index(int task)
{
    int i;
    for (i = 0; i < rt_n; i++)
        if (rt[i] == task)
            return i;
    return -1;
}

static int rmap_find(int ti, int hw)
{
    int i;
    for (i = rmap_n[ti] - 1; i >= 0; i--)
        if (rmap[ti][i].hw == hw)
            return rmap[ti][i].cap;
    return -1;
}

static int rmap_add(int ti, int hw, int cap)
{
    if (rmap_n[ti] >= R_MAP_MAX)
        return -1;
    rmap[ti][rmap_n[ti]].hw = hw;
    rmap[ti][rmap_n[ti]].cap = cap;
    rmap_n[ti]++;
    return 0;
}

/* Read the whole blob through its owner capability: compare every byte the
 * model already knows and learn the (unspecified) initial content once. */
static void rverify(int b)
{
    RBlob *bb = &rb[b];
    unsigned char buf[CAP_BLOB_BYTES];
    unsigned long i;
    long n;

    if (!bb->alive)
        return;
    REQ(bb->owner_cap >= 0 && rc[bb->owner_cap].alive &&
        rc[bb->owner_cap].blob == b && (rc[bb->owner_cap].rights & CAP_READ),
        "random: the owner capability of blob %d is unexpectedly unusable", b);

    n = cap_read(rc[bb->owner_cap].task, rc[bb->owner_cap].hw, 0, buf, bb->size);
    REQ(n == (long)bb->size,
        "random: verification read of blob %d returned %ld, expected %lu", b, n, bb->size);
    for (i = 0; i < bb->size; i++) {
        if (bb->known[i]) {
            REQ(buf[i] == bb->data[i],
                "random: blob %d byte %lu changed from 0x%02x to 0x%02x unexpectedly",
                b, i, (unsigned)bb->data[i], (unsigned)buf[i]);
        } else {
            bb->data[i] = buf[i];
            bb->known[i] = 1;
        }
    }
}

static void rcreate_blob(void)
{
    int ti, task, h, b, c, rr;
    unsigned long size, sz;

    if (rb_created >= R_OP_BUDGET_BLOBS || rb_n >= R_MAX_BLOBS || rc_n >= R_MAX_CAPS)
        return;
    ti = (int)(rnd64() % (unsigned long long)rt_n);
    if (rinst[ti] >= R_OP_BUDGET_INSTALLS)
        return;
    task = rt[ti];
    size = 1 + (unsigned long)(rnd64() % 64);
    h = cap_blob_create(task, size);
    REQ(h >= 0, "random: blob_create(task=%d,size=%lu) returned %d", task, size, h);

    b = rb_n++;
    rb[b].alive = 1;
    rb[b].owner = task;
    rb[b].size = size;
    memset(rb[b].known, 0, sizeof rb[b].known);
    rb[b].owner_cap = -1;

    c = rc_n++;
    rc[c].alive = 1;
    rc[c].blob = b;
    rc[c].rights = RIGHTS_ALL;
    rc[c].parent = -1;
    rc[c].task = task;
    rc[c].hw = h;
    rb[b].owner_cap = c;

    rinst[ti]++;
    rb_created++;
    REQ(rmap_add(ti, h, c) == 0, "random: handle map overflow");

    rr = cap_rights(task, h);
    REQ(rr == RIGHTS_ALL, "random: fresh owner capability rights 0x%x", rr);
    sz = cap_blob_size(task, h);
    REQ(sz == size, "random: fresh blob size %lu, expected %lu", sz, size);

    rverify(b);
}

static int rpick_alive(void)
{
    int idx[R_MAX_CAPS];
    int i, n = 0;
    for (i = 0; i < rc_n; i++)
        if (rc[i].alive)
            idx[n++] = i;
    if (n == 0)
        return -1;
    return idx[rnd64() % (unsigned long long)n];
}

static void rinvalidate_desc(int c)
{
    int i, guard;
    for (i = 0; i < rc_n; i++) {
        int p;
        if (!rc[i].alive || i == c)
            continue;
        p = rc[i].parent;
        guard = 0;
        while (p != -1 && guard++ < R_MAX_CAPS) {
            if (p == c) {
                rc[i].alive = 0;
                break;
            }
            p = rc[p].parent;
        }
    }
}

static void rinvalidate_blob(int b)
{
    int i;
    for (i = 0; i < rc_n; i++)
        if (rc[i].alive && rc[i].blob == b)
            rc[i].alive = 0;
}

static void rop_grant(void)
{
    static const int choices[] = {
        CAP_READ, CAP_WRITE, CAP_GRANT,
        CAP_READ | CAP_WRITE, CAP_READ | CAP_GRANT, CAP_WRITE | CAP_GRANT,
        CAP_READ | CAP_WRITE | CAP_GRANT,
        0, 8, CAP_READ | 8, -1
    };
    int c = rpick_alive();
    RCap *cc;
    int ti2, to, rights, expect, h, nc, rr;
    unsigned long sz;

    if (c < 0 || rc_n >= R_MAX_CAPS)
        return;
    cc = &rc[c];
    ti2 = (int)(rnd64() % (unsigned long long)rt_n);
    to = rt[ti2];
    if (to == cc->task)      /* self-grant is not specified; do not exercise */
        return;
    if (rinst[ti2] >= R_OP_BUDGET_INSTALLS)
        return;

    rights = choices[rnd64() % (unsigned long long)(sizeof choices / sizeof choices[0])];
    if (rights == 0 || (rights & ~RIGHTS_DEFINED_MASK))
        expect = -CAP_EINVAL;
    else if (!(cc->rights & CAP_GRANT) || (rights & ~cc->rights))
        expect = -CAP_EPERM;
    else
        expect = 0;

    h = cap_grant(cc->task, cc->hw, to, rights);
    if (expect != 0) {
        REQ(h == expect, "random: grant(rights=0x%x) from rights 0x%x returned %d, expected %d",
            (unsigned)rights, (unsigned)cc->rights, h, expect);
        return;
    }
    REQ(h >= 0, "random: a valid grant returned %d", h);

    nc = rc_n++;
    rc[nc].alive = 1;
    rc[nc].blob = cc->blob;
    rc[nc].rights = rights;
    rc[nc].parent = c;
    rc[nc].task = to;
    rc[nc].hw = h;
    rinst[ti2]++;
    REQ(rmap_add(ti2, h, nc) == 0, "random: handle map overflow");

    rr = cap_rights(to, h);
    REQ(rr == rights, "random: granted rights 0x%x, expected 0x%x", rr, (unsigned)rights);
    sz = cap_blob_size(to, h);
    REQ(sz == rb[cc->blob].size, "random: granted capability sees size %lu, expected %lu",
        sz, rb[cc->blob].size);
}

static void rop_revoke(void)
{
    int c = rpick_alive();
    int i, victim = -1, rr;
    RCap *cc;
    long n;

    if (c < 0)
        return;
    cc = &rc[c];

    for (i = rc_n - 1; i >= 0; i--) {
        int p, guard = 0, isdesc = 0;
        if (i == c || !rc[i].alive)
            continue;
        p = rc[i].parent;
        while (p != -1 && guard++ < R_MAX_CAPS) {
            if (p == c) {
                isdesc = 1;
                break;
            }
            p = rc[p].parent;
        }
        if (isdesc) {
            victim = i;
            break;
        }
    }

    REQ(cap_revoke(cc->task, cc->hw) == 0, "random: revoke returned nonzero");
    rinvalidate_desc(c);

    if (victim >= 0) {
        unsigned long sz = cap_blob_size(rc[victim].task, rc[victim].hw);
        REQ(sz == SIZE_INVALID, "random: a revoked descendant still reports size %lu", sz);
        n = cap_read(rc[victim].task, rc[victim].hw, 0, (unsigned char[1]){ 0 }, 1);
        REQ(n == -(long)CAP_EINVAL, "random: a revoked descendant read returned %ld", n);
    }

    rr = cap_rights(cc->task, cc->hw);
    REQ(rr == cc->rights, "random: revoke stripped the revoked-from capability's rights (0x%x)", rr);
}

static void rop_destroy(void)
{
    int c = rpick_alive();
    RCap *cc;
    RBlob *bb;
    int r;
    unsigned long sz;

    if (c < 0)
        return;
    cc = &rc[c];
    bb = &rb[cc->blob];
    REQ(bb->alive, "random: live capability points at a dead blob");

    r = cap_blob_destroy(cc->task, cc->hw);
    if (cc->task == bb->owner) {
        REQ(r == 0, "random: owner destroy returned %d", r);
        bb->alive = 0;
        rinvalidate_blob(cc->blob);
        sz = cap_blob_size(cc->task, cc->hw);
        REQ(sz == SIZE_INVALID, "random: destroyed capability still reports size %lu", sz);
    } else {
        REQ(r == -CAP_EPERM, "random: non-owner destroy returned %d, expected %d",
            r, -CAP_EPERM);
        REQ(bb->alive, "random: a refused destroy killed the blob");
        sz = cap_blob_size(cc->task, cc->hw);
        REQ(sz == bb->size, "random: a refused destroy damaged the blob (size %lu)", sz);
    }
}

static void rop_write(void)
{
    int c = rpick_alive();
    RCap *cc;
    RBlob *bb;
    unsigned long size, off = 0, len = 0;
    int inrange = 1, hasW;
    unsigned long long pick;
    unsigned char src[CAP_BLOB_BYTES + 8];
    const unsigned char *p;
    long expect, n;

    if (c < 0)
        return;
    cc = &rc[c];
    bb = &rb[cc->blob];
    REQ(bb->alive, "random: live capability points at a dead blob");
    size = bb->size;
    hasW = (cc->rights & CAP_WRITE) != 0;

    pick = rnd64() % 10;
    if (hasW && pick >= 7) {
        switch (rnd64() % 4) {
        case 0:
            off = size + 1 + (unsigned long)(rnd64() % 64);
            len = (unsigned long)(rnd64() % 8);
            break;
        case 1:
            off = size;
            len = 1 + (unsigned long)(rnd64() % 8);
            break;
        case 2:
            off = (unsigned long)-1;
            len = (unsigned long)(rnd64() % 4);
            break;
        default:
            off = (unsigned long)-1 - (unsigned long)(rnd64() % 16);
            len = 1 + (unsigned long)(rnd64() % 8);
            break;
        }
        inrange = (off <= size && len <= size - off);
    } else if (hasW && pick == 6) {
        off = (unsigned long)(rnd64() % (size + 1));
        len = 0;
        inrange = 1;
    } else {
        /* unambiguous case: in range, non-zero length */
        off = (unsigned long)(rnd64() % size);
        len = 1 + (unsigned long)(rnd64() % (size - off));
        inrange = 1;
    }

    fill_bytes(src, sizeof src, (unsigned)(rnd64() & 0xff));
    p = src;
    if (len > 0 && hasW && inrange && (rnd64() % 8) == 0)
        p = NULL;

    if (!hasW)
        expect = -CAP_EPERM;
    else if (!inrange)
        expect = -CAP_EFAULT;
    else if (len > 0 && p == NULL)
        expect = -CAP_EFAULT;
    else
        expect = (long)len;

    n = cap_write(cc->task, cc->hw, off, p, len);
    REQ(n == expect,
        "random: write(off=%lu,len=%lu,rights=0x%x,size=%lu) returned %ld, expected %ld",
        off, len, (unsigned)cc->rights, size, n, expect);
    if (n > 0) {
        memcpy(bb->data + off, p, (size_t)n);
        memset(bb->known + off, 1, (size_t)n);
    }
    rverify(cc->blob);
}

static void rop_read(void)
{
    int c = rpick_alive();
    RCap *cc;
    RBlob *bb;
    unsigned long size, off = 0, len = 0;
    int inrange = 1, hasR;
    unsigned long long pick;
    unsigned char dst[CAP_BLOB_BYTES + 8];
    void *p;
    long expect, n;
    size_t i;

    if (c < 0)
        return;
    cc = &rc[c];
    bb = &rb[cc->blob];
    REQ(bb->alive, "random: live capability points at a dead blob");
    size = bb->size;
    hasR = (cc->rights & CAP_READ) != 0;

    pick = rnd64() % 10;
    if (hasR && pick >= 7) {
        switch (rnd64() % 4) {
        case 0:
            off = size + 1 + (unsigned long)(rnd64() % 64);
            len = (unsigned long)(rnd64() % 8);
            break;
        case 1:
            off = size;
            len = 1 + (unsigned long)(rnd64() % 8);
            break;
        case 2:
            off = (unsigned long)-1;
            len = (unsigned long)(rnd64() % 4);
            break;
        default:
            off = (unsigned long)-1 - (unsigned long)(rnd64() % 16);
            len = 1 + (unsigned long)(rnd64() % 8);
            break;
        }
        inrange = (off <= size && len <= size - off);
    } else if (hasR && pick == 6) {
        off = (unsigned long)(rnd64() % (size + 1));
        len = 0;
        inrange = 1;
    } else {
        off = (unsigned long)(rnd64() % size);
        len = 1 + (unsigned long)(rnd64() % (size - off));
        inrange = 1;
    }

    memset(dst, 0xCC, sizeof dst);
    p = dst;
    if (len > 0 && hasR && inrange && (rnd64() % 8) == 0)
        p = NULL;

    if (!hasR)
        expect = -CAP_EPERM;
    else if (!inrange)
        expect = -CAP_EFAULT;
    else if (len > 0 && p == NULL)
        expect = -CAP_EFAULT;
    else
        expect = (long)len;

    n = cap_read(cc->task, cc->hw, off, p, len);
    REQ(n == expect,
        "random: read(off=%lu,len=%lu,rights=0x%x,size=%lu) returned %ld, expected %ld",
        off, len, (unsigned)cc->rights, size, n, expect);

    if (n > 0) {
        const unsigned char *got = (const unsigned char *)p;
        long k;
        for (k = 0; k < n; k++) {
            REQ(got[k] == bb->data[off + (unsigned long)k],
                "random: read returned 0x%02x at %lu, expected 0x%02x",
                (unsigned)got[k], off + (unsigned long)k,
                (unsigned)bb->data[off + (unsigned long)k]);
        }
    } else {
        for (i = 0; i < sizeof dst; i++)
            REQ(dst[i] == 0xCC, "random: a rejected read modified the destination buffer");
    }
}

static void rop_check(void)
{
    int c = rpick_alive();
    RCap *cc;
    RBlob *bb;
    int rr, i, deads[R_MAX_CAPS], nd = 0;
    unsigned long sz;
    long n;

    if (c < 0)
        return;
    cc = &rc[c];
    bb = &rb[cc->blob];
    REQ(bb->alive, "random: live capability points at a dead blob");

    rr = cap_rights(cc->task, cc->hw);
    REQ(rr == cc->rights, "random: cap_rights returned 0x%x, expected 0x%x",
        (unsigned)rr, (unsigned)cc->rights);
    sz = cap_blob_size(cc->task, cc->hw);
    REQ(sz == bb->size, "random: cap_blob_size returned %lu, expected %lu", sz, bb->size);

    for (i = 0; i < rc_n; i++)
        if (!rc[i].alive)
            deads[nd++] = i;
    if (nd > 0) {
        int d = deads[rnd64() % (unsigned long long)nd];
        sz = cap_blob_size(rc[d].task, rc[d].hw);
        REQ(sz == SIZE_INVALID, "random: a dead handle reports size %lu", sz);
        rr = cap_rights(rc[d].task, rc[d].hw);
        REQ(rr == -1, "random: a dead handle reports rights %d", rr);
        n = cap_read(rc[d].task, rc[d].hw, 0, (unsigned char[1]){ 0 }, 1);
        REQ(n == -(long)CAP_EINVAL, "random: a dead handle read returned %ld", n);
    }
}

static void rop_cross(void)
{
    int c = rpick_alive();
    RCap *cc;
    int ti1, ti2, to, r;
    unsigned long sz;
    long n;
    unsigned char byte = 0;

    if (c < 0)
        return;
    cc = &rc[c];
    ti1 = rt_index(cc->task);
    if (ti1 < 0)
        return;
    ti2 = (int)(rnd64() % (unsigned long long)rt_n);
    if (ti2 == ti1)
        return;
    /* only test when the value is not also a handle of the other task; a
     * collision of active handle values across tasks would itself be a
     * contract violation, but it is checked explicitly by the dedicated
     * locality test rather than treated as ambiguous here. */
    if (rmap_find(ti2, cc->hw) >= 0)
        return;
    to = rt[ti2];

    sz = cap_blob_size(to, cc->hw);
    REQ(sz == SIZE_INVALID, "random: a handle used with the wrong task reports size %lu", sz);
    r = cap_rights(to, cc->hw);
    REQ(r == -1, "random: a handle used with the wrong task reports rights %d", r);
    n = cap_read(to, cc->hw, 0, &byte, 1);
    REQ(n == -(long)CAP_EINVAL, "random: cross-task read returned %ld", n);
    n = cap_write(to, cc->hw, 0, &byte, 1);
    REQ(n == -(long)CAP_EINVAL, "random: cross-task write returned %ld", n);
    r = cap_grant(to, cc->hw, cc->task, CAP_READ);
    REQ(r == -CAP_EINVAL, "random: cross-task grant returned %d", r);
    r = cap_revoke(to, cc->hw);
    REQ(r == -CAP_EINVAL, "random: cross-task revoke returned %d", r);
    r = cap_blob_destroy(to, cc->hw);
    REQ(r == -CAP_EINVAL, "random: cross-task destroy returned %d", r);
}

static void t_random_model(const char *name, unsigned long long salt, int ops)
{
    int i, step;

    begin(name);
    cap_init();

    rt_n = 0;
    rc_n = 0;
    rb_n = 0;
    rb_created = 0;
    memset(rmap_n, 0, sizeof rmap_n);
    memset(rinst, 0, sizeof rinst);
    rng_s = salt | 1ULL;

    for (i = 0; i < 3; i++) {
        int t = cap_task_create();
        REQ(t >= 0, "random: task_create #%d returned %d", i, t);
        rt[rt_n++] = t;
    }

    rcreate_blob();
    rcreate_blob();

    for (step = 0; step < ops; step++) {
        int alive = 0;
        unsigned long long r;
        for (i = 0; i < rc_n; i++)
            if (rc[i].alive)
                alive++;
        if (alive == 0) {
            rcreate_blob();
            alive = 0;
            for (i = 0; i < rc_n; i++)
                if (rc[i].alive)
                    alive++;
            if (alive == 0)
                break;
            continue;
        }

        r = rnd64() % 100;
        if (r < 12)
            rcreate_blob();
        else if (r < 28)
            rop_grant();
        else if (r < 38)
            rop_revoke();
        else if (r < 48)
            rop_destroy();
        else if (r < 68)
            rop_write();
        else if (r < 86)
            rop_read();
        else if (r < 94)
            rop_check();
        else
            rop_cross();
    }

    for (i = 0; i < rc_n; i++) {
        int rr;
        unsigned long sz;
        if (!rc[i].alive)
            continue;
        rr = cap_rights(rc[i].task, rc[i].hw);
        REQ(rr == rc[i].rights, "random(final): cap_rights 0x%x, expected 0x%x",
            (unsigned)rr, (unsigned)rc[i].rights);
        sz = cap_blob_size(rc[i].task, rc[i].hw);
        REQ(sz == rb[rc[i].blob].size, "random(final): cap_blob_size %lu, expected %lu",
            sz, rb[rc[i].blob].size);
        REQ(rb[rc[i].blob].alive, "random(final): alive capability points at a dead blob");
    }
    for (i = 0; i < rb_n; i++)
        if (rb[i].alive)
            rverify(i);

    pass();
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
    unsigned long long seed = 0x5EEDC0FFEEULL;

    if (argc > 1) {
        char *end = NULL;
        unsigned long long v = strtoull(argv[1], &end, 0);
        if (end != argv[1] && end != NULL && *end == '\0')
            seed = v;
        else
            printf("NOTE invalid seed '%s', using default\n", argv[1]);
    }
    printf("SEED %llu\n", seed);

    t_init_and_task_ids();
    t_blob_create_validation();
    t_blob_table_capacity();
    t_cap_table_full();
    t_handle_task_locality();
    t_rights_and_grant_validation();
    t_independent_rights();
    t_range_and_pointer_rules();
    t_dead_handle_errors();
    t_revoke_cascade_chain();
    t_revoke_scope_independence();
    t_destroy_ownership();
    t_permanence_after_destroy();
    t_permanence_after_revoke();
    t_random_model("random_model_1", seed ^ 0x9E3779B97F4A7C15ULL, 400);
    t_random_model("random_model_2", seed ^ 0xC2B2AE3D27D4EB4FULL, 400);

    printf("SUMMARY %d passed, %d failed\n", g_passes, g_failures);
    if (g_failures != 0)
        return 1;
    printf("ALL BLIND TESTS PASSED\n");
    return 0;
}
