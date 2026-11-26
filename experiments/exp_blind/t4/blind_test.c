/*
 * blind_test.c -- contract-driven black-box test suite for kernel.h.
 *
 * Everything checked here is derived from contract.md (the oracle):
 *   section 1  model / steps / spawn / tid reuse / k_run
 *   section 2  READY FIFO scheduling, yield, "one invocation per step"
 *   section 3  k_state / k_current / k_exit / k_join
 *   section 4  blocking protocol (K_PENDING, retry, BLOCKED never invoked)
 *   section 5  locks (create/acquire/release/owner/destroy, FIFO, handoff,
 *              no barging, mutual exclusion, slot reuse)
 *   section 6  condition variables (wait/signal/broadcast FIFO, lock release
 *              and re-acquisition, queue-head insertion, no lost wakeups)
 *   section 7  error codes / non-step usage; initialisation resets tables
 *   section 8  nothing (explicit non-goals are not tested)
 *
 * No implementation is provided with this file: build it together with the
 * kernel.c under test.
 *
 * Usage:  ./blind_test [seed]
 */

#include "kernel.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* reporting                                                           */
/* ------------------------------------------------------------------ */

static int g_fail;

static void check(int ok, const char *name, const char *fmt, ...)
{
    if (ok) {
        printf("PASS %s\n", name);
        return;
    }
    g_fail++;
    printf("FAIL %s: ", name);
    {
        va_list ap;
        va_start(ap, fmt);
        vprintf(fmt, ap);
        va_end(ap);
    }
    printf("\n");
}

/* ------------------------------------------------------------------ */
/* tracing                                                             */
/* ------------------------------------------------------------------ */

#define TRACE_MAX 32768

static int g_invocations;
static int g_log[TRACE_MAX];
static int g_logn;
static int g_trace[TRACE_MAX];

static void log_reset(void)
{
    g_logn = 0;
    g_invocations = 0;
}

static void logv(int v)
{
    if (g_logn < TRACE_MAX)
        g_log[g_logn++] = v;
}

static int log_is(const int *want, int n)
{
    int i;
    if (g_logn != n)
        return 0;
    for (i = 0; i < n; i++)
        if (g_log[i] != want[i])
            return 0;
    return 1;
}

static void log_show(char *buf, int cap)
{
    int i, off = 0;
    buf[0] = '\0';
    for (i = 0; i < g_logn && off < cap - 16; i++)
        off += snprintf(buf + off, (size_t)(cap - off), "%s%d", i ? " " : "",
                        g_log[i]);
}

/* ------------------------------------------------------------------ */
/* deterministic randomness (xorshift32)                               */
/* ------------------------------------------------------------------ */

static unsigned next_rand(unsigned *s)
{
    unsigned x = *s;
    if (x == 0)
        x = 1u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

/* ------------------------------------------------------------------ */
/* thread contexts and step functions                                  */
/* ------------------------------------------------------------------ */

/* Generic counter thread: logs its tag, stays READY, exits on the cap-th
 * invocation.  Also latches k_current() so main can verify tid identity. */
typedef struct {
    int cap;
    int count;
    int tag;
    int tid_seen;
    int bad;
} Basic;

static void basic_fn(void *p)
{
    Basic *b = (Basic *)p;
    int cur;

    g_invocations++;
    cur = k_current();
    if (cur < 0)
        b->bad = 1;
    else if (b->tid_seen == -2)
        b->tid_seen = cur;
    else if (b->tid_seen != cur)
        b->bad = 1;
    logv(b->tag);
    b->count++;
    if (b->count >= b->cap)
        k_exit();
}

/* yield thread: the statement after k_yield() must still run in the same
 * step (contract 2: yield only re-queues, it does not end the invocation). */
typedef struct {
    int cap;
    int calls;
    int after;
    int tag;
    int bad;
} Yw;

static void yield_fn(void *p)
{
    Yw *y = (Yw *)p;
    g_invocations++;
    if (k_current() < 0)
        y->bad = 1;
    y->calls++;
    logv(y->tag);
    k_yield();
    y->after++;
    if (y->calls >= y->cap)
        k_exit();
}

/* Thread that acquires a private lock and then blocks on a condition that is
 * never signalled: used to prove k_run stops when nothing is READY. */
typedef struct {
    int lock;
    int cond;
    int phase;
    int bad;
} BC;

static void bc_fn(void *p)
{
    BC *b = (BC *)p;
    g_invocations++;
    switch (b->phase) {
    case 0:
        if (k_lock_acquire(b->lock) != 0) {
            b->bad = 1;
            k_exit();
            return;
        }
        b->phase = 1;
        return;
    case 1:
        b->phase = 2;
        if (k_cond_wait(b->cond, b->lock) != K_PENDING) {
            b->bad = 1;
            k_exit();
            return;
        }
        return;
    default:
        k_exit();
        return;
    }
}

/* Lock holder: acquires, spins while g_go == 0, then releases and exits. */
static int g_go;
static int g_go2;

typedef struct {
    int lock;
    int phase;
    int r;
    int spins;
    int bad;
} Holder;

static void holder_fn(void *p)
{
    Holder *h = (Holder *)p;
    g_invocations++;
    switch (h->phase) {
    case 0:
        h->r = k_lock_acquire(h->lock);
        if (h->r != 0) {
            h->bad = 1;
            k_exit();
            return;
        }
        h->phase = 1;
        return;
    case 1:
        h->spins++;
        if (!g_go)
            return;
        h->r = k_lock_release(h->lock);
        if (h->r != 0)
            h->bad = 1;
        h->phase = 2;
        k_exit();
        return;
    default:
        k_exit();
        return;
    }
}

/* Lock waiter: first acquire must return K_PENDING, the retry must return 0.
 * It then holds for one observable step before releasing. */
typedef struct {
    int lock;
    int phase;
    int tid;
    int first_ret;
    int retry_ret;
    int retries;
    int got;
    int released;
    int done;
    int inv;
    int bad;
} LWait;

static void lwait_fn(void *p)
{
    LWait *w = (LWait *)p;
    g_invocations++;
    w->inv++;
    if (k_current() != w->tid)
        w->bad = 1;
    switch (w->phase) {
    case 0:
        w->first_ret = k_lock_acquire(w->lock);
        if (w->first_ret == K_PENDING) {
            w->phase = 1;
            return;
        }
        if (w->first_ret == 0) {
            w->got = 1;
            w->phase = 2;
            return;
        }
        w->bad = 1;
        k_exit();
        return;
    case 1:
        w->retry_ret = k_lock_acquire(w->lock);
        if (w->retry_ret == K_PENDING) {
            w->retries++;
            return;
        }
        if (w->retry_ret != 0) {
            w->bad = 1;
            k_exit();
            return;
        }
        w->got = 1;
        logv(w->tid);
        w->phase = 2;
        return;
    case 2:
        if (k_lock_release(w->lock) != 0)
            w->bad = 1;
        w->released = 1;
        w->done = 1;
        w->phase = 3;
        k_exit();
        return;
    default:
        k_exit();
        return;
    }
}

/* Ready spinner: tries to acquire a lock, logs success, releases, exits.
 * A gated spinner stays READY without touching the lock until g_go2 is set;
 * this lets main place a READY (not queued) thread right after a handoff. */
typedef struct {
    int lock;
    int tid;
    int gated;
    int idle;
    int pending;
    int got;
    int done;
    int inv;
    int bad;
} Spin;

static void spin_fn(void *p)
{
    Spin *s = (Spin *)p;
    int r;

    g_invocations++;
    s->inv++;
    if (k_current() != s->tid)
        s->bad = 1;
    if (s->gated && !g_go2) {
        s->idle++;
        return;
    }
    r = k_lock_acquire(s->lock);
    if (r == K_PENDING) {
        s->pending++;
        return;
    }
    if (r != 0) {
        s->bad = 1;
        k_exit();
        return;
    }
    s->got++;
    logv(s->tid);
    if (k_lock_release(s->lock) != 0)
        s->bad = 1;
    s->done = 1;
    k_exit();
}

/* Joiner. */
typedef struct {
    int target;
    int phase;
    int tag;
    int first_ret;
    int ret;
    int state_at_retry;
    int done;
    int inv;
    int bad;
} JWait;

static void jwait_fn(void *p)
{
    JWait *j = (JWait *)p;
    g_invocations++;
    j->inv++;
    if (j->phase == 0) {
        j->first_ret = k_join(j->target);
        if (j->first_ret == K_PENDING) {
            j->phase = 1;
            return;
        }
        j->ret = j->first_ret;
        if (j->ret != 0)
            j->bad = 1;
        j->done = 1;
        logv(j->tag);
        k_exit();
        return;
    }
    j->ret = k_join(j->target);
    if (j->ret == K_PENDING)
        return;
    if (j->ret != 0)
        j->bad = 1;
    j->state_at_retry = k_state(j->target);
    j->done = 1;
    logv(j->tag);
    k_exit();
}

/* Join error probes (self / out-of-range). */
typedef struct {
    int r_self;
    int r_unknown;
    int r_range;
    int marker;
} JBad;

static void jbad_fn(void *p)
{
    JBad *b = (JBad *)p;
    g_invocations++;
    b->r_self = k_join(k_current());
    b->r_unknown = k_join(-1);
    b->r_range = k_join(K_MAX_THREADS);
    b->marker = 1;
    k_exit();
}

/* Join on an already exited thread must complete in the same step. */
typedef struct {
    int target;
    int r;
    int marker;
} JNow;

static void jnow_fn(void *p)
{
    JNow *j = (JNow *)p;
    g_invocations++;
    j->r = k_join(j->target);
    j->marker = 1;
    k_exit();
}

/* Condition-variable waiter.
 *   phase 0: acquire the associated lock (may block on the lock queue)
 *   phase 1: (optional gate) then first k_cond_wait -- must return K_PENDING
 *   phase 2: retry k_cond_wait -- K_PENDING means still waiting, 0 means woken
 *   phase 3: hold the lock one observable step, then release and exit
 */
typedef struct {
    int lock;
    int cond;
    int phase;
    int tid;
    int tag;
    int acq_ret;
    int first_ret;
    int retry_ret;
    int owns_at_retry;
    int woke;
    int released;
    int gated;
    int gate_open;
    int inv;
    int bad;
} CW;

static void cw_fn(void *p)
{
    CW *w = (CW *)p;
    g_invocations++;
    w->inv++;
    if (k_current() != w->tid)
        w->bad = 1;
    switch (w->phase) {
    case 0:
        w->acq_ret = k_lock_acquire(w->lock);
        if (w->acq_ret == K_PENDING)
            return;
        if (w->acq_ret != 0) {
            w->bad = 1;
            k_exit();
            return;
        }
        w->phase = 1;
        return;
    case 1:
        if (w->gated && !w->gate_open)
            return;
        w->first_ret = k_cond_wait(w->cond, w->lock);
        if (w->first_ret == K_PENDING) {
            w->phase = 2;
            return;
        }
        w->bad = 1;
        k_exit();
        return;
    case 2:
        w->retry_ret = k_cond_wait(w->cond, w->lock);
        if (w->retry_ret == K_PENDING)
            return;
        if (w->retry_ret != 0) {
            w->bad = 1;
            k_exit();
            return;
        }
        w->owns_at_retry = (k_lock_owner(w->lock) == w->tid) ? 1 : 0;
        w->woke = 1;
        logv(w->tag);
        w->phase = 3;
        return;
    case 3:
        if (k_lock_release(w->lock) != 0)
            w->bad = 1;
        w->released = 1;
        w->phase = 4;
        k_exit();
        return;
    default:
        k_exit();
        return;
    }
}

/* Signaller / broadcaster: mode 1 = signal, mode 2 = broadcast. */
typedef struct {
    int cond;
    int mode;
    int ret;
    int done;
    int inv;
} Sig;

static void sig_fn(void *p)
{
    Sig *s = (Sig *)p;
    g_invocations++;
    s->inv++;
    if (s->mode == 2)
        s->ret = k_cond_broadcast(s->cond);
    else
        s->ret = k_cond_signal(s->cond);
    s->done = 1;
    k_exit();
}

/* cond_wait error probe: caller does not own the lock. */
typedef struct {
    int lock;
    int cond;
    int r1;
    int r2;
    int r3;
    int marker;
} BadCW;

static void badcw_fn(void *p)
{
    BadCW *b = (BadCW *)p;
    g_invocations++;
    b->r1 = k_cond_wait(b->cond, b->lock);
    b->marker = 1;
    b->r2 = k_join(-1);
    b->r3 = k_join(k_current());
    k_exit();
}

/* Destroy probe while another thread owns the lock. */
typedef struct {
    int lock;
    int other;
    int r1;
    int r2;
    int r3;
    int inv;
} Dst;

static void dst_fn(void *p)
{
    Dst *d = (Dst *)p;
    g_invocations++;
    d->inv++;
    d->r1 = k_lock_destroy(d->lock);
    d->r2 = k_lock_destroy(-1);
    d->r3 = k_lock_owner(d->other);
    k_exit();
}

/* Single-step lock operations, including release by a non-owner. */
typedef struct {
    int lock;
    int lock2;
    int tid;
    int r_acq;
    int r_rel_other;
    int r_rel;
    int r_rel2;
    int owner_before;
    int owner_after;
    int owner2_after;
    int bad;
} LockOps;

static void lockops_fn(void *p)
{
    LockOps *o = (LockOps *)p;
    g_invocations++;
    o->r_acq = k_lock_acquire(o->lock);
    o->owner_before = k_lock_owner(o->lock);
    o->r_rel_other = k_lock_release(o->lock2); /* free lock, caller not owner */
    o->r_rel = k_lock_release(o->lock);
    o->owner_after = k_lock_owner(o->lock);
    o->r_rel2 = k_lock_release(o->lock); /* no longer the owner */
    o->owner2_after = k_lock_owner(o->lock2);
    if (o->r_acq != 0)
        o->bad = 1;
    k_exit();
}

/* Release a lock owned by another thread. */
typedef struct {
    int lock;
    int r;
    int done;
} RelOther;

static void relother_fn(void *p)
{
    RelOther *o = (RelOther *)p;
    g_invocations++;
    o->r = k_lock_release(o->lock);
    o->done = 1;
    k_exit();
}

/* Stress worker: one acquire/release critical section per step. */
typedef struct {
    int lock;
    int tid;
    int iters;
    int done;
    int pending;
    int bad;
    int yield_after;
} Stress;

static int g_cs_now;
static int g_cs_max;
static int g_cs_violation;
static long g_counter;

static void stress_fn(void *p)
{
    Stress *s = (Stress *)p;
    int r, rr;

    g_invocations++;
    logv(s->tid);
    if (k_current() != s->tid) {
        s->bad = 1;
        k_exit();
        return;
    }
    if (s->done >= s->iters) {
        k_exit();
        return;
    }
    r = k_lock_acquire(s->lock);
    if (r == K_PENDING) {
        s->pending++;
        return;
    }
    if (r != 0) {
        s->bad = 1;
        k_exit();
        return;
    }
    /* critical section */
    if (g_cs_now != 0)
        g_cs_violation = 1;
    g_cs_now++;
    if (g_cs_now > g_cs_max)
        g_cs_max = g_cs_now;
    if (k_lock_owner(s->lock) != s->tid)
        s->bad = 1;
    g_counter++;
    rr = k_lock_release(s->lock);
    g_cs_now--;
    if (rr != 0) {
        s->bad = 1;
        k_exit();
        return;
    }
    s->done++;
    if (s->done >= s->iters) {
        k_exit();
        return;
    }
    if (s->yield_after)
        k_yield();
}

/* ================================================================== */
/* tests                                                              */
/* ================================================================== */

/* ---- section 1: init / spawn / state / k_run basics ---------------- */

static void test_init_and_spawn(void)
{
    Basic b[K_MAX_THREADS];
    int tids[K_MAX_THREADS];
    int i, j, ok, r;

    k_init();
    log_reset();

    check(k_current() == K_TID_NONE, "current_outside_step_none",
          "k_current()=%d", k_current());

    r = k_run(10);
    check(r == 0, "run_empty_zero", "k_run(10)=%d", r);

    r = k_spawn(NULL, NULL);
    check(r == K_TID_NONE, "spawn_null_none", "k_spawn(NULL)=%d", r);

    for (i = 0; i < K_MAX_THREADS; i++) {
        memset(&b[i], 0, sizeof b[i]);
        b[i].cap = 1000;
        b[i].tag = i + 1;
        b[i].tid_seen = -2;
        tids[i] = k_spawn(basic_fn, &b[i]);
    }
    ok = 1;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (tids[i] < 0 || tids[i] >= K_MAX_THREADS)
            ok = 0;
        for (j = 0; j < i; j++)
            if (tids[i] == tids[j])
                ok = 0;
        if (k_state(tids[i]) != K_READY)
            ok = 0;
    }
    check(ok, "spawn_tids_unique_ready", "tid out of range, duplicate or not READY");

    r = k_spawn(basic_fn, &b[0]);
    check(r == K_TID_NONE, "spawn_full_none", "k_spawn on full table=%d", r);

    check(k_state(-1) == K_UNUSED && k_state(-12345) == K_UNUSED &&
              k_state(K_MAX_THREADS) == K_UNUSED && k_state(1000) == K_UNUSED,
          "state_out_of_range_unused", "-1=%d K_MAX=%d 1000=%d", k_state(-1),
          k_state(K_MAX_THREADS), k_state(1000));

    log_reset();
    r = k_run(-1);
    check(r == -1 && g_invocations == 0, "run_negative_minus_one",
          "k_run(-1)=%d invocations=%d", r, g_invocations);

    r = k_run(0);
    check(r == 0 && g_invocations == 0, "run_zero_no_steps",
          "k_run(0)=%d invocations=%d", r, g_invocations);

    k_init();
    ok = 1;
    for (i = 0; i < K_MAX_THREADS; i++)
        if (k_state(tids[i]) != K_UNUSED)
            ok = 0;
    check(ok, "init_clears_threads", "a thread survived k_init");

    {
        Basic one;
        int t0, q, unused_ok = 1;

        memset(&one, 0, sizeof one);
        one.cap = 5;
        one.tag = 1;
        one.tid_seen = -2;
        t0 = k_spawn(basic_fn, &one);
        for (q = 0; q < K_MAX_THREADS; q++)
            if (q != t0 && k_state(q) != K_UNUSED)
                unused_ok = 0;
        check(unused_ok, "state_unused_slot",
              "a tid that was never spawned is not K_UNUSED");
    }
}

static void test_slot_reuse(void)
{
    Basic b[K_MAX_THREADS];
    int tids[K_MAX_THREADS];
    int i, freed, nt;

    k_init();
    log_reset();
    for (i = 0; i < K_MAX_THREADS; i++) {
        memset(&b[i], 0, sizeof b[i]);
        b[i].cap = 1;
        b[i].tag = i + 1;
        b[i].tid_seen = -2;
        tids[i] = k_spawn(basic_fn, &b[i]);
    }
    /* run one thread to completion: its slot must become reusable */
    {
        int j, exited = -1;
        for (i = 0; i < 20 && exited < 0; i++) {
            k_run(1);
            for (j = 0; j < K_MAX_THREADS; j++)
                if (k_state(tids[j]) == K_EXITED)
                    exited = tids[j];
        }
        check(exited >= 0, "slot_reuse_subject_exited", "no thread exited");
        freed = exited;
    }
    nt = k_spawn(basic_fn, &b[0]);
    check(freed >= 0 && nt == freed, "slot_reuse_same_tid",
          "new tid=%d freed=%d", nt, freed);
    check(k_state(nt) == K_READY, "slot_reuse_thread_ready", "state=%d",
          k_state(nt));
    check(k_spawn(NULL, NULL) == K_TID_NONE, "slot_reuse_table_still_full",
          "table should be full again");
}

/* ---- section 2: scheduling ---------------------------------------- */

static void test_scheduling(void)
{
    Basic b[3];
    int tids[3];
    int i, r, one, before, total, want[9];
    char buf[128];

    /* one invocation per step, READY FIFO round robin */
    k_init();
    log_reset();
    for (i = 0; i < 2; i++) {
        memset(&b[i], 0, sizeof b[i]);
        b[i].cap = 10;
        b[i].tag = i + 1;
        b[i].tid_seen = -2;
        tids[i] = k_spawn(basic_fn, &b[i]);
    }
    one = 1;
    for (i = 0; i < 8; i++) {
        before = g_invocations;
        r = k_run(1);
        if (r != 1 || g_invocations != before + 1)
            one = 0;
    }
    check(one, "one_invocation_per_step", "k_run(1) ran %d steps (log %d)",
          g_invocations, g_logn);
    {
        int want8[8] = {1, 2, 1, 2, 1, 2, 1, 2};
        check(log_is(want8, 8), "fifo_round_robin", "trace=%s", (log_show(buf, sizeof buf), buf));
    }
    check(b[0].tid_seen == tids[0] && b[1].tid_seen == tids[1] &&
              b[0].bad == 0 && b[1].bad == 0,
          "current_matches_tid", "k_current() wrong inside step");

    before = g_invocations;
    r = k_run(0);
    check(r == 0 && g_invocations == before, "run_zero_no_steps2",
          "k_run(0)=%d", r);
    r = k_run(-1);
    check(r == -1 && g_invocations == before, "run_negative_minus_one2",
          "k_run(-1)=%d", r);
    r = k_run(1000);
    check(r == 12, "run_returns_remaining", "k_run(1000)=%d expected 12", r);
    check(k_state(tids[0]) == K_EXITED && k_state(tids[1]) == K_EXITED,
          "threads_exit_after_cap", "state=%d/%d", k_state(tids[0]),
          k_state(tids[1]));
    check(k_run(5) == 0, "run_empty_after_exit", "still READY after all exited");

    /* exact step accounting with three threads */
    k_init();
    log_reset();
    for (i = 0; i < 3; i++) {
        memset(&b[i], 0, sizeof b[i]);
        b[i].cap = 3;
        b[i].tag = i + 1;
        b[i].tid_seen = -2;
        tids[i] = k_spawn(basic_fn, &b[i]);
    }
    r = k_run(2);
    check(r == 2, "run_respects_max_steps", "k_run(2)=%d", r);
    r = k_run(1000);
    total = 2 + r;
    check(total == 9, "run_exact_step_count", "total steps=%d expected 9", total);
    for (i = 0; i < 9; i++)
        want[i] = (i % 3) + 1;
    check(log_is(want, 9), "fifo_three_way", "trace=%s",
          (log_show(buf, sizeof buf), buf));

    /* k_run stops when every thread is blocked */
    {
        BC a, c;
        int la, ca, lb, cb, ta, tb;

        k_init();
        log_reset();
        la = k_lock_create();
        ca = k_cond_create();
        lb = k_lock_create();
        cb = k_cond_create();
        memset(&a, 0, sizeof a);
        memset(&c, 0, sizeof c);
        a.lock = la;
        a.cond = ca;
        c.lock = lb;
        c.cond = cb;
        if (la >= 0 && ca >= 0 && lb >= 0 && cb >= 0) {
            ta = k_spawn(bc_fn, &a);
            tb = k_spawn(bc_fn, &c);
            r = k_run(1000);
            check(r == 4, "run_stops_all_blocked", "k_run=%d expected 4", r);
            check(k_state(ta) == K_BLOCKED && k_state(tb) == K_BLOCKED,
                  "blocked_state_after_wait", "%d/%d", k_state(ta), k_state(tb));
            check(k_run(50) == 0, "run_zero_when_all_blocked",
                  "a blocked thread was invoked");
            check(a.bad == 0 && c.bad == 0, "blocking_protocol_codes",
                  "cond_wait did not return K_PENDING");
        } else {
            check(0, "run_stops_all_blocked_setup", "setup failed");
        }
    }
}

/* ---- section 2/3: yield and exit ----------------------------------. */

static void test_yield_exit(void)
{
    Yw y[2];
    int tids[2], i, r, want[4] = {1, 2, 1, 2};
    char buf[64];

    k_init();
    log_reset();
    for (i = 0; i < 2; i++) {
        memset(&y[i], 0, sizeof y[i]);
        y[i].cap = 2;
        y[i].tag = i + 1;
        tids[i] = k_spawn(yield_fn, &y[i]);
    }
    r = k_run(1);
    check(r == 1 && y[0].calls == 1 && y[0].after == 1,
          "yield_continues_same_step", "calls=%d after=%d", y[0].calls,
          y[0].after);
    check(k_state(tids[0]) == K_READY, "yield_stays_ready", "state=%d",
          k_state(tids[0]));

    /* yield/exit outside a step must have no effect (clause 2/3) */
    k_exit();
    k_yield();
    check(k_state(tids[0]) == K_READY && k_state(tids[1]) == K_READY,
          "outside_step_exit_yield_no_effect", "state=%d/%d", k_state(tids[0]),
          k_state(tids[1]));

    r = k_run(1000);
    check(r == 3, "yield_run_remaining", "k_run=%d expected 3", r);
    check(log_is(want, 4), "yield_trace", "trace=%s", (log_show(buf, sizeof buf), buf));
    check(y[0].bad == 0 && y[1].bad == 0, "yield_no_errors", "bad flag set");
}

/* ---- section 3: join ----------------------------------------------- */

static void test_join(void)
{
    Basic t;
    JWait j1, j2;
    int tt, j1t, j2t, i, want[2] = {1, 2};
    char buf[64];

    k_init();
    log_reset();
    memset(&t, 0, sizeof t);
    t.cap = 2;
    t.tag = 99;
    t.tid_seen = -2;
    tt = k_spawn(basic_fn, &t);
    memset(&j1, 0, sizeof j1);
    memset(&j2, 0, sizeof j2);
    j1.target = tt;
    j1.tag = 1;
    j2.target = tt;
    j2.tag = 2;
    j1t = k_spawn(jwait_fn, &j1);
    j2t = k_spawn(jwait_fn, &j2);

    /* Both joiners must block while the target is still alive (the target
     * needs two turns, the joiners one each).  Drive by condition rather
     * than by fixed step numbers. */
    i = 0;
    while (!(j1.phase == 1 && j2.phase == 1) && i < 50) {
        k_run(1);
        i++;
    }
    check(j1.phase == 1 && k_state(j1t) == K_BLOCKED, "join_blocks_caller",
          "phase=%d first_ret=%d state=%d", j1.phase, j1.first_ret,
          k_state(j1t));
    check(j2.phase == 1 && k_state(j2t) == K_BLOCKED, "join_second_blocks",
          "phase=%d first_ret=%d state=%d", j2.phase, j2.first_ret,
          k_state(j2t));
    check(j1.first_ret == K_PENDING && j2.first_ret == K_PENDING,
          "join_first_ret_pending", "ret=%d/%d", j1.first_ret, j2.first_ret);
    check(k_state(tt) != K_EXITED, "join_target_alive_while_joiners_block",
          "target exited before the joiners blocked");

    i = 0;
    while (k_state(tt) != K_EXITED && i < 50) {
        k_run(1);
        i++;
    }
    check(k_state(tt) == K_EXITED, "join_target_exited", "state=%d",
          k_state(tt));
    check(k_state(j1t) == K_READY && k_state(j2t) == K_READY,
          "join_wakes_all", "state=%d/%d", k_state(j1t), k_state(j2t));
    log_reset(); /* keep only the joiners' completion order in the trace */
    i = 0;
    while (!(j1.done && j2.done) && i < 50) {
        k_run(1);
        i++;
    }
    check(j1.done && j2.done, "join_completes", "joiners stuck");
    check(j1.ret == 0 && j2.ret == 0, "join_retry_zero", "ret=%d/%d", j1.ret,
          j2.ret);
    check(j1.state_at_retry == K_EXITED && j2.state_at_retry == K_EXITED,
          "join_retry_sees_exited", "state=%d/%d", j1.state_at_retry,
          j2.state_at_retry);
    check(log_is(want, 2), "join_wake_order_fifo", "trace=%s",
          (log_show(buf, sizeof buf), buf));
    check(t.count == 2, "join_target_not_reinvoked", "count=%d", t.count);
    check(j1.bad == 0 && j2.bad == 0, "join_no_errors", "bad flag set");

    /* self join and unknown tids */
    k_init();
    log_reset();
    {
        JBad b;
        int bt;
        memset(&b, 0, sizeof b);
        bt = k_spawn(jbad_fn, &b);
        k_run(1);
        check(b.r_self == -K_EINVAL && b.r_unknown == -K_EINVAL &&
                  b.r_range == -K_EINVAL,
              "join_self_unknown_einval", "got %d/%d/%d", b.r_self,
              b.r_unknown, b.r_range);
        check(b.marker == 1 && k_state(bt) == K_EXITED,
              "join_errors_do_not_block", "marker=%d", b.marker);
    }

    /* joining an already exited thread returns 0 without blocking */
    k_init();
    log_reset();
    {
        Basic t2;
        JNow jn;
        int t2t, jnt, r2;

        memset(&t2, 0, sizeof t2);
        t2.cap = 1;
        t2.tag = 7;
        t2.tid_seen = -2;
        t2t = k_spawn(basic_fn, &t2);
        k_run(1);
        memset(&jn, 0, sizeof jn);
        jn.target = t2t;
        jnt = k_spawn(jnow_fn, &jn);
        r2 = k_run(1);
        check(r2 == 1 && jn.marker == 1 && jn.r == 0 &&
                  k_state(jnt) == K_EXITED,
              "join_exited_immediate", "r=%d marker=%d", jn.r, jn.marker);
    }
}

/* ---- sections 5/6: object tables, handles, reuse ------------------- */

static void test_tables(void)
{
    int lh[K_MAX_LOCKS], ch[K_MAX_CONDS];
    int i, j, ok, d, nl, nc;

    k_init();
    ok = 1;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        lh[i] = k_lock_create();
        if (lh[i] < 0)
            ok = 0;
        for (j = 0; j < i; j++)
            if (lh[i] == lh[j])
                ok = 0;
    }
    check(ok, "lock_create_distinct", "bad or duplicate lock handles");
    check(k_lock_create() == K_HANDLE_NONE, "lock_table_full",
          "9th lock create did not return K_HANDLE_NONE");

    ok = 1;
    for (i = 0; i < K_MAX_CONDS; i++) {
        ch[i] = k_cond_create();
        if (ch[i] < 0)
            ok = 0;
        for (j = 0; j < i; j++)
            if (ch[i] == ch[j])
                ok = 0;
    }
    check(ok, "cond_create_distinct", "bad or duplicate cond handles");
    check(k_cond_create() == K_HANDLE_NONE, "cond_table_full",
          "9th cond create did not return K_HANDLE_NONE");

    d = k_lock_destroy(lh[3]);
    check(d == 0, "lock_destroy_free_ok", "got %d", d);
    /* the freed slot must be usable again: a new create succeeds, yields a
     * handle that is not one of the still-live handles and behaves as a
     * fresh (unowned) lock, and the table is full again afterwards. */
    nl = k_lock_create();
    ok = (nl >= 0);
    for (j = 0; j < K_MAX_LOCKS; j++)
        if (j != 3 && nl == lh[j])
            ok = 0;
    check(ok, "lock_slot_reuse", "new=%d after destroying %d", nl, lh[3]);
    check(nl >= 0 && k_lock_owner(nl) == K_TID_NONE,
          "lock_slot_reuse_is_fresh", "owner=%d", k_lock_owner(nl));
    check(k_lock_create() == K_HANDLE_NONE, "lock_table_full_again",
          "table should be full again");

    d = k_cond_destroy(ch[5]);
    check(d == 0, "cond_destroy_free_ok", "got %d", d);
    nc = k_cond_create();
    ok = (nc >= 0);
    for (j = 0; j < K_MAX_CONDS; j++)
        if (j != 5 && nc == ch[j])
            ok = 0;
    check(ok, "cond_slot_reuse", "new=%d after destroying %d", nc, ch[5]);
    check(k_cond_create() == K_HANDLE_NONE, "cond_table_full_again",
          "cond table should be full again");

    /* k_init drops every object */
    {
        int pl = lh[0], pc = ch[0];
        k_init();
        check(k_lock_owner(pl) == K_TID_NONE, "init_clears_locks",
              "owner=%d after k_init", k_lock_owner(pl));
        check(k_cond_destroy(pc) == -K_EINVAL, "init_clears_conds",
              "stale cond handle still valid after k_init");
        check(k_lock_create() >= 0 && k_cond_create() >= 0,
              "tables_usable_after_init", "create failed after k_init");
    }
}

/* ---- section 5: lock error codes / ownership ----------------------- */

static void test_lock_ops(void)
{
    LockOps o;
    int l1, l2, ot;

    k_init();
    log_reset();
    l1 = k_lock_create();
    l2 = k_lock_create();
    if (l1 < 0 || l2 < 0) {
        check(0, "lock_ops_setup", "lock_create failed");
        return;
    }
    memset(&o, 0, sizeof o);
    o.lock = l1;
    o.lock2 = l2;
    ot = k_spawn(lockops_fn, &o);
    k_run(1);
    check(o.bad == 0 && o.r_acq == 0, "lock_acquire_free_zero", "r=%d",
          o.r_acq);
    check(o.owner_before == ot, "lock_owner_caller", "owner=%d tid=%d",
          o.owner_before, ot);
    check(o.r_rel_other == -K_EPERM, "lock_release_nonowner_eperm", "got %d",
          o.r_rel_other);
    check(o.owner2_after == K_TID_NONE, "lock_release_eperm_no_state",
          "free lock owner changed to %d", o.owner2_after);
    check(o.r_rel == 0, "lock_release_owner_zero", "got %d", o.r_rel);
    check(o.owner_after == K_TID_NONE, "lock_release_owner_none", "owner=%d",
          o.owner_after);
    check(o.r_rel2 == -K_EPERM, "lock_release_twice_eperm", "got %d", o.r_rel2);
    check(k_lock_owner(l1) == K_TID_NONE, "lock_release_state_after",
          "owner=%d", k_lock_owner(l1));

    /* release of a lock owned by somebody else must not change the owner */
    k_init();
    log_reset();
    g_go = 0;
    {
        Holder h;
        RelOther ro;
        int ht, i;

        l1 = k_lock_create();
        l2 = k_lock_create();
        memset(&h, 0, sizeof h);
        h.lock = l1;
        ht = k_spawn(holder_fn, &h);
        for (i = 0; i < 20 && h.phase == 0; i++)
            k_run(1);
        memset(&ro, 0, sizeof ro);
        ro.lock = l1;
        k_spawn(relother_fn, &ro);
        for (i = 0; i < 20 && !ro.done; i++)
            k_run(1);
        check(ro.done && ro.r == -K_EPERM, "lock_release_other_eperm",
              "got %d", ro.r);
        check(k_lock_owner(l1) == ht, "lock_release_other_no_state",
              "owner=%d expected %d", k_lock_owner(l1), ht);
        check(h.bad == 0, "lock_holder_no_error", "bad flag set");
    }
}

/* ---- section 5: contention, FIFO, handoff, no barging -------------- */

static void test_lock_contention(void)
{
    Holder h;
    LWait w1, w2, w3;
    Spin s1, s2;
    Dst d;
    int L, L2, ht, t1, t2, t3, st, s2t, i, ok, want[5];
    int inv1, inv2, inv3, invs;
    char buf[128];

    k_init();
    log_reset();
    g_go = 0;
    g_go2 = 0;

    L = k_lock_create();
    L2 = k_lock_create();
    if (L < 0 || L2 < 0) {
        check(0, "contention_setup", "lock_create failed");
        return;
    }
    memset(&h, 0, sizeof h);
    h.lock = L;
    ht = k_spawn(holder_fn, &h);
    for (i = 0; i < 20 && h.phase == 0; i++)
        k_run(1);
    check(h.phase == 1 && k_lock_owner(L) == ht, "holder_acquires_free_lock",
          "phase=%d owner=%d", h.phase, k_lock_owner(L));
    if (h.phase != 1)
        return;

    memset(&d, 0, sizeof d);
    d.lock = L;
    d.other = L2;
    k_spawn(dst_fn, &d);

    memset(&w1, 0, sizeof w1);
    memset(&w2, 0, sizeof w2);
    memset(&w3, 0, sizeof w3);
    w1.lock = w2.lock = w3.lock = L;
    t1 = k_spawn(lwait_fn, &w1);
    w1.tid = t1;
    t2 = k_spawn(lwait_fn, &w2);
    w2.tid = t2;
    t3 = k_spawn(lwait_fn, &w3);
    w3.tid = t3;

    memset(&s1, 0, sizeof s1);
    memset(&s2, 0, sizeof s2);
    s1.lock = s2.lock = L;
    s1.gated = 0;
    s2.gated = 1;
    st = k_spawn(spin_fn, &s1);
    s1.tid = st;
    s2t = k_spawn(spin_fn, &s2);
    s2.tid = s2t;

    i = 0;
    while (!(w1.phase == 1 && w2.phase == 1 && w3.phase == 1 &&
             s1.pending == 1) &&
           i < 200) {
        k_run(1);
        i++;
    }
    check(w1.phase == 1 && w2.phase == 1 && w3.phase == 1 && s1.pending == 1,
          "contended_acquire_pending", "phases %d/%d/%d spin=%d", w1.phase,
          w2.phase, w3.phase, s1.pending);
    check(w1.first_ret == K_PENDING && w2.first_ret == K_PENDING &&
              w3.first_ret == K_PENDING,
          "contended_acquire_code", "returns %d/%d/%d", w1.first_ret,
          w2.first_ret, w3.first_ret);
    check(k_state(t1) == K_BLOCKED && k_state(t2) == K_BLOCKED &&
              k_state(t3) == K_BLOCKED && k_state(st) == K_BLOCKED,
          "waiter_states_blocked", "states %d/%d/%d/%d", k_state(t1),
          k_state(t2), k_state(t3), k_state(st));
    check(k_lock_owner(L) == ht, "owner_stable_with_waiters", "owner=%d",
          k_lock_owner(L));
    check(d.r1 == -K_EBUSY && d.r2 == -K_EINVAL && d.r3 == K_TID_NONE,
          "destroy_busy_owned", "r=%d/%d/%d", d.r1, d.r2, d.r3);
    check(k_lock_owner(L) == ht, "destroy_busy_no_state", "owner=%d",
          k_lock_owner(L));

    /* blocked threads must not be invoked at all */
    inv1 = w1.inv;
    inv2 = w2.inv;
    inv3 = w3.inv;
    invs = s1.inv;
    for (i = 0; i < 6; i++)
        k_run(1);
    check(w1.inv == inv1 && w2.inv == inv2 && w3.inv == inv3 &&
              s1.inv == invs,
          "blocked_not_invoked", "invocations changed while BLOCKED");

    /* release: ownership must transfer immediately, before the waiter runs */
    g_go = 1;
    i = 0;
    while (h.phase == 1 && i < 20) {
        k_run(1);
        i++;
    }
    check(h.phase == 2 && h.bad == 0, "holder_release_ok", "phase=%d r=%d",
          h.phase, h.r);
    check(k_lock_owner(L) == t1, "handoff_immediate", "owner=%d expected %d",
          k_lock_owner(L), t1);
    check(k_state(t1) == K_READY, "handoff_waiter_ready", "state=%d",
          k_state(t1));
    check(w1.got == 0, "handoff_before_run", "waiter already ran");

    /* a thread that is merely READY must not steal the handed-off lock */
    g_go2 = 1;
    i = 0;
    while (s2.pending == 0 && s2.done == 0 && i < 50) {
        k_run(1);
        i++;
    }
    check(s2.pending == 1 && s2.done == 0, "ready_cannot_overtake",
          "pending=%d done=%d", s2.pending, s2.done);

    i = 0;
    while (!w1.got && i < 100) {
        k_run(1);
        i++;
    }
    check(w1.got == 1 && w1.retry_ret == 0, "handoff_chain_retry_zero",
          "got=%d retry=%d", w1.got, w1.retry_ret);
    check(k_lock_owner(L) == t1, "handoff_chain_owner_1", "owner=%d", 
          k_lock_owner(L));
    k_run(1); /* w1 releases */
    check(k_lock_owner(L) == t2 && w2.got == 0, "handoff_chain_2",
          "owner=%d expected %d w2.got=%d", k_lock_owner(L), t2, w2.got);

    i = 0;
    while (!w2.got && i < 100) {
        k_run(1);
        i++;
    }
    check(w2.got == 1 && w2.retry_ret == 0, "handoff_chain_3",
          "got=%d retry=%d", w2.got, w2.retry_ret);
    k_run(1);
    check(k_lock_owner(L) == t3 && w3.got == 0, "handoff_chain_4",
          "owner=%d expected %d", k_lock_owner(L), t3);

    i = 0;
    while (!w3.got && i < 100) {
        k_run(1);
        i++;
    }
    check(w3.got == 1 && w3.retry_ret == 0, "handoff_chain_5",
          "got=%d retry=%d", w3.got, w3.retry_ret);
    k_run(1);
    check(k_lock_owner(L) == st && s1.got == 0, "handoff_chain_6",
          "owner=%d expected %d", k_lock_owner(L), st);

    i = 0;
    while (!s1.done && i < 100) {
        k_run(1);
        i++;
    }
    check(s1.done == 1 && k_lock_owner(L) == s2t, "handoff_chain_7",
          "owner=%d expected %d", k_lock_owner(L), s2t);
    i = 0;
    while (!s2.done && i < 100) {
        k_run(1);
        i++;
    }
    check(s2.done == 1 && k_lock_owner(L) == K_TID_NONE, "chain_end_free",
          "owner=%d", k_lock_owner(L));

    want[0] = t1;
    want[1] = t2;
    want[2] = t3;
    want[3] = st;
    want[4] = s2t;
    ok = log_is(want, 5);
    check(ok, "handoff_order_fifo", "trace=%s", (log_show(buf, sizeof buf), buf));
    check(w1.bad == 0 && w2.bad == 0 && w3.bad == 0 && s1.bad == 0 &&
              s2.bad == 0 && h.bad == 0 && d.inv > 0,
          "contention_no_errors", "bad flag set");
}

/* ---- section 5/6: error codes outside / inside a step -------------- */

static void test_errors(void)
{
    int L, C, r;

    k_init();
    log_reset();
    L = k_lock_create();
    C = k_cond_create();
    if (L < 0 || C < 0) {
        check(0, "errors_setup", "create failed");
        return;
    }
    r = k_lock_acquire(L);
    check(r == -K_EINVAL, "acquire_outside_step_einval", "got %d", r);
    check(k_lock_owner(L) == K_TID_NONE, "acquire_outside_no_owner",
          "owner=%d", k_lock_owner(L));
    r = k_lock_acquire(-1);
    check(r == -K_EINVAL, "acquire_invalid_einval", "got %d", r);
    r = k_lock_acquire(K_MAX_LOCKS);
    check(r == -K_EINVAL, "acquire_range_einval", "got %d", r);
    r = k_lock_release(-1);
    check(r == -K_EINVAL, "release_invalid_einval", "got %d", r);
    r = k_lock_destroy(-1);
    check(r == -K_EINVAL, "destroy_invalid_einval", "got %d", r);
    r = k_lock_destroy(K_MAX_LOCKS);
    check(r == -K_EINVAL, "destroy_range_einval", "got %d", r);
    check(k_lock_owner(-1) == K_TID_NONE && k_lock_owner(K_MAX_LOCKS) == K_TID_NONE,
          "owner_invalid_none", "%d/%d", k_lock_owner(-1),
          k_lock_owner(K_MAX_LOCKS));

    r = k_cond_wait(C, L);
    check(r == -K_EINVAL, "cond_wait_outside_step_einval", "got %d", r);
    r = k_cond_wait(-1, L);
    check(r == -K_EINVAL, "cond_wait_bad_cond_einval", "got %d", r);
    r = k_cond_wait(C, -1);
    check(r == -K_EINVAL, "cond_wait_bad_lock_einval", "got %d", r);
    r = k_cond_signal(-1);
    check(r == -K_EINVAL, "cond_signal_invalid_einval", "got %d", r);
    r = k_cond_broadcast(-1);
    check(r == -K_EINVAL, "cond_broadcast_invalid_einval", "got %d", r);
    r = k_cond_destroy(-1);
    check(r == -K_EINVAL, "cond_destroy_invalid_einval", "got %d", r);
    r = k_cond_destroy(K_MAX_CONDS);
    check(r == -K_EINVAL, "cond_destroy_range_einval", "got %d", r);
    check(k_cond_destroy(C) == 0, "cond_unused_no_waiter",
          "empty cond reported busy");

    /* cond_wait by a thread that does not own the lock */
    k_init();
    log_reset();
    g_go = 0;
    {
        Holder h;
        BadCW b;
        int l1, c1, ht, i;

        l1 = k_lock_create();
        c1 = k_cond_create();
        memset(&h, 0, sizeof h);
        h.lock = l1;
        ht = k_spawn(holder_fn, &h);
        for (i = 0; i < 20 && h.phase == 0; i++)
            k_run(1);
        memset(&b, 0, sizeof b);
        b.lock = l1;
        b.cond = c1;
        k_spawn(badcw_fn, &b);
        for (i = 0; i < 20 && b.marker == 0; i++)
            k_run(1);
        check(b.r1 == -K_EINVAL, "cond_wait_not_owner_einval", "got %d", b.r1);
        check(b.marker == 1, "cond_wait_not_owner_no_block",
              "caller was blocked or did not continue");
        check(b.r2 == -K_EINVAL && b.r3 == -K_EINVAL,
              "join_errors_inside_step", "got %d/%d", b.r2, b.r3);
        check(k_lock_owner(l1) == ht, "cond_wait_error_owner_unchanged",
              "owner=%d expected %d", k_lock_owner(l1), ht);
        check(k_cond_destroy(c1) == 0, "cond_wait_error_no_waiter",
              "failed cond_wait left a waiter behind");
    }
}

/* ---- section 6: wait / signal basics ------------------------------- */

static void test_cond_basic(void)
{
    int L, C, wt, r, i;

    k_init();
    log_reset();
    L = k_lock_create();
    C = k_cond_create();
    if (L < 0 || C < 0) {
        check(0, "cond_basic_setup", "create failed");
        return;
    }

    /* signal with no waiter: returns 0 and must not be remembered */
    {
        Sig s0;
        memset(&s0, 0, sizeof s0);
        s0.cond = C;
        s0.mode = 1;
        k_spawn(sig_fn, &s0);
        r = k_run(1);
        check(r == 1 && s0.done == 1 && s0.ret == 0, "cond_signal_empty_ok",
              "r=%d done=%d ret=%d", r, s0.done, s0.ret);
    }

    {
        CW w;
        memset(&w, 0, sizeof w);
        w.lock = L;
        w.cond = C;
        wt = k_spawn(cw_fn, &w);
        w.tid = wt;

        i = 0;
        while (w.phase < 2 && i < 50) {
            k_run(1);
            i++;
        }
        check(w.phase == 2 && k_state(wt) == K_BLOCKED, "cond_wait_blocks",
              "phase=%d state=%d", w.phase, k_state(wt));
        check(w.first_ret == K_PENDING, "cond_first_wait_pending",
              "got %d", w.first_ret);
        check(k_lock_owner(L) == K_TID_NONE, "cond_wait_releases_lock",
              "owner=%d", k_lock_owner(L));
        check(k_cond_destroy(C) == -K_EBUSY, "cond_destroy_busy",
              "cond with a waiter was not busy");
        check(k_lock_owner(L) == K_TID_NONE, "cond_destroy_busy_no_state",
              "owner=%d", k_lock_owner(L));

        /* the stale signal from before must not wake this waiter */
        for (i = 0; i < 30; i++)
            k_run(1);
        check(k_state(wt) == K_BLOCKED && w.woke == 0,
              "cond_no_spurious_wake", "state=%d woke=%d", k_state(wt),
              w.woke);
        check(w.inv == 2, "cond_blocked_not_invoked", "invocations=%d",
              w.inv);

        {
            Sig s1;
            memset(&s1, 0, sizeof s1);
            s1.cond = C;
            s1.mode = 1;
            k_spawn(sig_fn, &s1);
            i = 0;
            while (!s1.done && i < 20) {
                k_run(1);
                i++;
            }
            check(s1.ret == 0, "cond_signal_zero", "got %d", s1.ret);
        }
        check(k_lock_owner(L) == wt, "cond_signal_immediate_owner",
              "owner=%d expected %d", k_lock_owner(L), wt);
        check(k_state(wt) == K_READY, "cond_woken_ready", "state=%d",
              k_state(wt));
        check(w.woke == 0, "cond_woken_not_run_yet", "waiter ran inside signal step");

        i = 0;
        while (!w.released && i < 100) {
            k_run(1);
            i++;
        }
        check(w.woke == 1 && w.retry_ret == 0, "cond_retry_zero",
              "woke=%d retry=%d", w.woke, w.retry_ret);
        check(w.owns_at_retry == 1, "cond_retry_holds_lock",
              "k_cond_wait returned without owning the lock");
        check(w.bad == 0, "cond_waiter_no_errors", "bad flag set");
        check(k_state(wt) == K_EXITED && k_lock_owner(L) == K_TID_NONE,
              "cond_after_done_free", "state=%d owner=%d", k_state(wt),
              k_lock_owner(L));
        check(k_cond_destroy(C) == 0 && k_lock_destroy(L) == 0,
              "cond_destroy_empty_ok", "cleanup destroy failed");
    }
}

/* ---- section 6: cond_wait releases the lock to its queue head ------ */

static void test_cond_handoff(void)
{
    int L, C, wt, i;
    CW w;
    LWait q;

    k_init();
    log_reset();
    L = k_lock_create();
    C = k_cond_create();
    if (L < 0 || C < 0) {
        check(0, "cond_handoff_setup", "create failed");
        return;
    }
    memset(&w, 0, sizeof w);
    w.lock = L;
    w.cond = C;
    w.gated = 1;
    wt = k_spawn(cw_fn, &w);
    w.tid = wt;
    for (i = 0; i < 20 && w.phase == 0; i++)
        k_run(1);
    check(w.phase == 1 && k_lock_owner(L) == wt, "cond_handoff_holds_lock",
          "phase=%d owner=%d", w.phase, k_lock_owner(L));

    memset(&q, 0, sizeof q);
    q.lock = L;
    {
        int qt = k_spawn(lwait_fn, &q);
        q.tid = qt;
        for (i = 0; i < 50 && q.phase == 0; i++)
            k_run(1);
        check(q.phase == 1 && k_state(q.tid) == K_BLOCKED,
              "cond_lock_waiter_queued", "phase=%d state=%d", q.phase,
              k_state(q.tid));
        check(k_lock_owner(L) == wt, "cond_lock_owner_unchanged", "owner=%d",
              k_lock_owner(L));

        w.gate_open = 1;
        i = 0;
        while (w.phase < 2 && i < 50) {
            k_run(1);
            i++;
        }
        check(w.phase == 2 && k_state(wt) == K_BLOCKED,
              "cond_wait_blocks_after_gate", "phase=%d state=%d", w.phase,
              k_state(wt));
        check(k_lock_owner(L) == q.tid, "cond_wait_hands_lock_to_queue",
              "owner=%d expected %d", k_lock_owner(L), q.tid);
        check(k_state(q.tid) == K_READY && q.got == 0,
              "cond_queue_waiter_ready", "state=%d got=%d", k_state(q.tid),
              q.got);

        i = 0;
        while (!q.done && i < 100) {
            k_run(1);
            i++;
        }
        check(q.done && q.retry_ret == 0, "cond_queue_waiter_acquires",
              "done=%d retry=%d", q.done, q.retry_ret);
        check(k_lock_owner(L) == K_TID_NONE, "cond_lock_free_after_queue",
              "owner=%d", k_lock_owner(L));

        {
            Sig s;
            memset(&s, 0, sizeof s);
            s.cond = C;
            s.mode = 1;
            k_spawn(sig_fn, &s);
            i = 0;
            while (!s.done && i < 20) {
                k_run(1);
                i++;
            }
            check(k_lock_owner(L) == wt, "cond_signal_after_queue_owner",
                  "owner=%d expected %d", k_lock_owner(L), wt);
        }
        i = 0;
        while (!w.released && i < 100) {
            k_run(1);
            i++;
        }
        check(w.woke == 1 && w.retry_ret == 0 && w.owns_at_retry == 1,
              "cond_wait_completes_after_handoff", "woke=%d retry=%d owns=%d",
              w.woke, w.retry_ret, w.owns_at_retry);
        check(w.bad == 0 && q.bad == 0, "cond_handoff_no_errors",
              "bad flag set");
    }
}

/* ---- section 6: waiter FIFO, single signal ------------------------- */

static void test_cond_fifo(void)
{
    int L, C, t1, t2, i, want[2] = {1, 2};
    char buf[64];
    CW w1, w2;

    k_init();
    log_reset();
    L = k_lock_create();
    C = k_cond_create();
    if (L < 0 || C < 0) {
        check(0, "cond_fifo_setup", "create failed");
        return;
    }
    memset(&w1, 0, sizeof w1);
    memset(&w2, 0, sizeof w2);
    w1.lock = w2.lock = L;
    w1.cond = w2.cond = C;
    w1.tag = 1;
    w2.tag = 2;
    t1 = k_spawn(cw_fn, &w1);
    w1.tid = t1;
    for (i = 0; i < 50 && w1.phase < 2; i++)
        k_run(1);
    check(w1.phase == 2 && k_state(t1) == K_BLOCKED, "cond_fifo_first_waits",
          "phase=%d state=%d", w1.phase, k_state(t1));

    t2 = k_spawn(cw_fn, &w2);
    w2.tid = t2;
    for (i = 0; i < 50 && w2.phase < 2; i++)
        k_run(1);
    check(w2.phase == 2 && k_state(t2) == K_BLOCKED, "cond_fifo_second_waits",
          "phase=%d state=%d", w2.phase, k_state(t2));
    check(k_lock_owner(L) == K_TID_NONE, "cond_fifo_lock_free", "owner=%d",
          k_lock_owner(L));
    check(k_cond_destroy(C) == -K_EBUSY, "cond_fifo_two_waiters_busy",
          "cond should have two waiters");

    {
        Sig s;
        memset(&s, 0, sizeof s);
        s.cond = C;
        s.mode = 1;
        k_spawn(sig_fn, &s);
        i = 0;
        while (!s.done && i < 20) {
            k_run(1);
            i++;
        }
    }
    check(k_lock_owner(L) == t1, "cond_signal_longest_waiter",
          "owner=%d expected %d", k_lock_owner(L), t1);
    check(k_state(t1) == K_READY && k_state(t2) == K_BLOCKED,
          "cond_signal_wakes_one", "states %d/%d", k_state(t1), k_state(t2));

    i = 0;
    while (!w1.released && i < 100) {
        k_run(1);
        i++;
    }
    check(w1.woke == 1 && w1.retry_ret == 0, "cond_fifo_first_completes",
          "woke=%d retry=%d", w1.woke, w1.retry_ret);
    check(k_lock_owner(L) == K_TID_NONE, "cond_fifo_lock_free_again",
          "owner=%d", k_lock_owner(L));

    /* one signal wakes exactly one waiter; no stale wakeups */
    for (i = 0; i < 20; i++)
        k_run(1);
    check(k_state(t2) == K_BLOCKED && w2.woke == 0, "cond_one_wakes_one",
          "state=%d woke=%d", k_state(t2), w2.woke);

    {
        Sig s;
        memset(&s, 0, sizeof s);
        s.cond = C;
        s.mode = 1;
        k_spawn(sig_fn, &s);
        i = 0;
        while (!s.done && i < 20) {
            k_run(1);
            i++;
        }
    }
    check(k_lock_owner(L) == t2, "cond_second_signal", "owner=%d expected %d",
          k_lock_owner(L), t2);
    i = 0;
    while (!w2.released && i < 100) {
        k_run(1);
        i++;
    }
    check(w2.woke == 1 && w2.retry_ret == 0, "cond_fifo_second_completes",
          "woke=%d retry=%d", w2.woke, w2.retry_ret);
    check(log_is(want, 2), "cond_fifo_log", "trace=%s",
          (log_show(buf, sizeof buf), buf));
    check(w1.bad == 0 && w2.bad == 0, "cond_fifo_no_errors", "bad flag set");
}

/* ---- section 6: broadcast ----------------------------------------- */

static void test_cond_broadcast(void)
{
    int L, C, ta, tb, tc, i, want[3] = {1, 2, 3};
    char buf[64];
    CW a, b, c;

    k_init();
    log_reset();
    L = k_lock_create();
    C = k_cond_create();
    if (L < 0 || C < 0) {
        check(0, "broadcast_setup", "create failed");
        return;
    }
    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    memset(&c, 0, sizeof c);
    a.lock = b.lock = c.lock = L;
    a.cond = b.cond = c.cond = C;
    a.tag = 1;
    b.tag = 2;
    c.tag = 3;
    ta = k_spawn(cw_fn, &a);
    a.tid = ta;
    for (i = 0; i < 50 && a.phase < 2; i++)
        k_run(1);
    tb = k_spawn(cw_fn, &b);
    b.tid = tb;
    for (i = 0; i < 50 && b.phase < 2; i++)
        k_run(1);
    tc = k_spawn(cw_fn, &c);
    c.tid = tc;
    for (i = 0; i < 50 && c.phase < 2; i++)
        k_run(1);
    check(a.phase == 2 && b.phase == 2 && c.phase == 2,
          "broadcast_three_waiters", "phases %d/%d/%d", a.phase, b.phase,
          c.phase);
    check(k_state(ta) == K_BLOCKED && k_state(tb) == K_BLOCKED &&
              k_state(tc) == K_BLOCKED,
          "broadcast_waiters_blocked", "states %d/%d/%d", k_state(ta),
          k_state(tb), k_state(tc));
    check(k_lock_owner(L) == K_TID_NONE, "broadcast_lock_free", "owner=%d",
          k_lock_owner(L));

    {
        Sig s;
        memset(&s, 0, sizeof s);
        s.cond = C;
        s.mode = 2;
        k_spawn(sig_fn, &s);
        i = 0;
        while (!s.done && i < 20) {
            k_run(1);
            i++;
        }
        check(s.ret == 0, "broadcast_returns_zero", "got %d", s.ret);
    }
    check(k_lock_owner(L) == ta, "broadcast_first_owns",
          "owner=%d expected %d", k_lock_owner(L), ta);
    check(k_state(ta) == K_READY, "broadcast_first_ready", "state=%d",
          k_state(ta));

    i = 0;
    while (!(a.released && b.released && c.released) && i < 300) {
        k_run(1);
        i++;
    }
    check(a.released && b.released && c.released, "broadcast_all_return",
          "released %d/%d/%d", a.released, b.released, c.released);
    check(a.woke == 1 && b.woke == 1 && c.woke == 1 &&
              a.retry_ret == 0 && b.retry_ret == 0 && c.retry_ret == 0,
          "broadcast_all_woken", "woke %d/%d/%d", a.woke, b.woke, c.woke);
    check(a.owns_at_retry == 1 && b.owns_at_retry == 1 &&
              c.owns_at_retry == 1,
          "broadcast_all_hold_lock", "owns %d/%d/%d", a.owns_at_retry,
          b.owns_at_retry, c.owns_at_retry);
    check(log_is(want, 3), "broadcast_fifo_order", "trace=%s",
          (log_show(buf, sizeof buf), buf));
    check(k_lock_owner(L) == K_TID_NONE, "broadcast_end_free", "owner=%d",
          k_lock_owner(L));
    check(a.bad == 0 && b.bad == 0 && c.bad == 0, "broadcast_no_errors",
          "bad flag set");
}

/* ---- section 6: signal moves the waiter to the lock-queue head ----- */

static void test_cond_queue_head(void)
{
    int L, C, wt, ht, qt, i;
    CW w;
    Holder h;
    LWait q;

    k_init();
    log_reset();
    g_go = 0;
    L = k_lock_create();
    C = k_cond_create();
    if (L < 0 || C < 0) {
        check(0, "queue_head_setup", "create failed");
        return;
    }

    memset(&w, 0, sizeof w);
    w.lock = L;
    w.cond = C;
    w.gated = 1;
    wt = k_spawn(cw_fn, &w);
    w.tid = wt;
    for (i = 0; i < 20 && w.phase == 0; i++)
        k_run(1);
    w.gate_open = 1;
    for (i = 0; i < 50 && w.phase < 2; i++)
        k_run(1);
    check(w.phase == 2 && k_state(wt) == K_BLOCKED &&
              k_lock_owner(L) == K_TID_NONE,
          "queue_head_waiter_blocked", "phase=%d state=%d owner=%d", w.phase,
          k_state(wt), k_lock_owner(L));

    memset(&h, 0, sizeof h);
    h.lock = L;
    ht = k_spawn(holder_fn, &h);
    for (i = 0; i < 20 && h.phase == 0; i++)
        k_run(1);
    check(h.phase == 1 && k_lock_owner(L) == ht, "queue_head_holder_owns",
          "phase=%d owner=%d", h.phase, k_lock_owner(L));

    memset(&q, 0, sizeof q);
    q.lock = L;
    qt = k_spawn(lwait_fn, &q);
    q.tid = qt;
    for (i = 0; i < 50 && q.phase == 0; i++)
        k_run(1);
    check(q.phase == 1 && k_state(qt) == K_BLOCKED,
          "queue_head_lock_waiter", "phase=%d state=%d", q.phase, k_state(qt));

    {
        Sig s;
        memset(&s, 0, sizeof s);
        s.cond = C;
        s.mode = 1;
        k_spawn(sig_fn, &s);
        i = 0;
        while (!s.done && i < 20) {
            k_run(1);
            i++;
        }
    }
    check(k_lock_owner(L) == ht, "signal_moves_not_owns", "owner=%d expected %d",
          k_lock_owner(L), ht);
    check(k_state(wt) == K_READY, "signal_waiter_ready", "state=%d",
          k_state(wt));

    /* the signalled waiter retries, cannot take the lock, stays queued */
    {
        int inv0 = w.inv;
        i = 0;
        while (w.inv == inv0 && i < 50) {
            k_run(1);
            i++;
        }
        check(w.inv > inv0, "signal_waiter_retried", "waiter never ran");
        check(w.phase == 2 && k_state(wt) == K_BLOCKED,
              "signal_waiter_requeued", "phase=%d state=%d", w.phase,
              k_state(wt));
        check(k_lock_owner(L) == ht, "signal_waiter_retry_pending",
              "owner=%d", k_lock_owner(L));
        check(q.got == 0, "signal_queue_waiter_still_blocked", "q.got=%d",
              q.got);
    }

    g_go = 1;
    i = 0;
    while (h.phase == 1 && i < 50) {
        k_run(1);
        i++;
    }
    check(h.phase == 2, "signal_holder_released", "phase=%d", h.phase);
    check(k_lock_owner(L) == wt, "release_goes_to_signalled_head",
          "owner=%d expected %d", k_lock_owner(L), wt);
    check(k_state(wt) == K_READY && q.got == 0,
          "signalled_head_before_queue", "state=%d q.got=%d", k_state(wt),
          q.got);

    i = 0;
    while (!w.woke && i < 100) {
        k_run(1);
        i++;
    }
    check(w.woke == 1 && w.retry_ret == 0 && w.owns_at_retry == 1,
          "signal_head_acquires", "woke=%d retry=%d owns=%d", w.woke,
          w.retry_ret, w.owns_at_retry);
    k_run(1); /* w releases */
    check(k_lock_owner(L) == qt, "queue_waiter_after_head", "owner=%d expected %d",
          k_lock_owner(L), qt);
    i = 0;
    while (!q.done && i < 100) {
        k_run(1);
        i++;
    }
    check(q.done && q.retry_ret == 0, "queue_waiter_finishes", "done=%d",
          q.done);
    check(k_lock_owner(L) == K_TID_NONE, "queue_head_end_free", "owner=%d",
          k_lock_owner(L));
    check(w.bad == 0 && q.bad == 0 && h.bad == 0, "queue_head_no_errors",
          "bad flag set");
}

/* ---- sections 2/4/5: seeded deterministic stress ------------------- */

static void stress_run(unsigned seed, int *steps_out, int *ok_out,
                       int *expected_out)
{
    unsigned st = seed ? seed : 1u;
    int n, i, j, guard, ok = 1, expected = 0;
    int nlocks, nt;
    int locks[4];
    Stress th[K_MAX_THREADS];
    int tids[K_MAX_THREADS];

    k_init();
    log_reset();
    g_cs_now = 0;
    g_cs_max = 0;
    g_cs_violation = 0;
    g_counter = 0;

    nlocks = 1 + (int)(next_rand(&st) % 3u); /* 1..3 locks */
    for (i = 0; i < nlocks; i++) {
        locks[i] = k_lock_create();
        if (locks[i] < 0)
            ok = 0;
    }
    nt = 3 + (int)(next_rand(&st) % 4u); /* 3..6 threads */
    if (nt > K_MAX_THREADS)
        nt = K_MAX_THREADS;
    memset(th, 0, sizeof th);
    for (i = 0; i < nt; i++) {
        th[i].lock = locks[next_rand(&st) % (unsigned)nlocks];
        th[i].iters = 2 + (int)(next_rand(&st) % 2u);
        th[i].yield_after = (int)(next_rand(&st) % 2u);
        th[i].tid = -1;
        expected += th[i].iters;
    }
    for (i = 0; i < nt; i++)
        tids[i] = k_spawn(stress_fn, &th[i]);
    for (i = 0; i < nt; i++) {
        th[i].tid = tids[i];
        if (tids[i] < 0)
            ok = 0;
    }

    *steps_out = 0;
    for (guard = 0; guard < 20000; guard++) {
        int slice = 1 + (int)(next_rand(&st) % 3u);
        int alldone = 1;

        n = k_run(slice);
        *steps_out += n;
        if (n > slice)
            ok = 0;
        if (g_cs_now != 0)
            ok = 0;
        if (g_cs_violation)
            ok = 0;
        if (g_cs_max > 1)
            ok = 0;
        for (i = 0; i < nt; i++)
            if (th[i].bad)
                ok = 0;
        for (j = 0; j < nlocks; j++) {
            int ow = k_lock_owner(locks[j]);
            if (ow != K_TID_NONE && k_state(ow) != K_READY)
                ok = 0;
        }
        for (i = 0; i < nt; i++)
            if (th[i].done < th[i].iters)
                alldone = 0;
        if (alldone)
            break;
        if (n == 0) {
            ok = 0;
            break;
        }
    }
    if (guard >= 20000)
        ok = 0;
    for (i = 0; i < nt; i++)
        if (th[i].done != th[i].iters)
            ok = 0;
    if (g_counter != (long)expected)
        ok = 0;
    for (j = 0; j < nlocks; j++)
        if (k_lock_owner(locks[j]) != K_TID_NONE)
            ok = 0;
    *ok_out = ok;
    *expected_out = expected;
}

static void test_stress(unsigned seed)
{
    int steps1 = 0, ok1 = 0, exp1 = 0, steps2 = 0, ok2 = 0, exp2 = 0, n1;

    stress_run(seed, &steps1, &ok1, &exp1);
    n1 = g_logn;
    if (n1 > TRACE_MAX)
        n1 = TRACE_MAX;
    memcpy(g_trace, g_log, (size_t)n1 * sizeof(int));
    stress_run(seed, &steps2, &ok2, &exp2);

    check(ok1 && ok2, "stress_completes", "invariants ok=%d/%d", ok1, ok2);
    check(exp1 == exp2 && g_counter == (long)exp2, "stress_counter_value",
          "expected=%d/%d counter=%ld", exp1, exp2, g_counter);
    check(g_cs_max <= 1, "stress_mutual_exclusion", "max concurrent=%d",
          g_cs_max);
    check(n1 == g_logn && steps1 == steps2 &&
              memcmp(g_trace, g_log, (size_t)n1 * sizeof(int)) == 0,
          "stress_deterministic_same_seed", "traces differ (n=%d/%d steps=%d/%d)",
          n1, g_logn, steps1, steps2);
}

/* ================================================================== */

int main(int argc, char **argv)
{
    unsigned seed = 0xC0FFEEu;

    if (argc > 1)
        seed = (unsigned)strtoul(argv[1], NULL, 0);

    test_init_and_spawn();
    test_slot_reuse();
    test_scheduling();
    test_yield_exit();
    test_join();
    test_tables();
    test_lock_ops();
    test_lock_contention();
    test_errors();
    test_cond_basic();
    test_cond_handoff();
    test_cond_fifo();
    test_cond_broadcast();
    test_cond_queue_head();
    test_stress(seed);

    if (g_fail != 0) {
        printf("%d BLIND TEST(S) FAILED\n", g_fail);
        return 1;
    }
    printf("ALL BLIND TESTS PASSED\n");
    return 0;
}
