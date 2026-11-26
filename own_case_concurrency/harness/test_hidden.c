/*
 * Hidden suite for the deterministic cooperative kernel task (T4).
 *
 * The oracle is harness/requirements.md; this file implements it test by test.
 * Build: gcc -O1 -g -I../task test_hidden.c <kernel.c> -o test_hidden
 *
 * The suite plays three roles: user threads (the thread functions), the driver
 * (k_init/k_spawn/k_run and, where the contract allows, signal/broadcast/destroy)
 * and the verifier (it tracks which thread ran in which step and checks states).
 * Thread ids are always taken from k_spawn's return value and stored in g_tid[];
 * a thread refers to itself through those slots, never through a hard-coded id.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../task/kernel.h"

static char last_fail[256];

static int fail(const char *m) {
    snprintf(last_fail, sizeof last_fail, "%s", m);
    return 0;
}

/* ---- driver-side bookkeeping ------------------------------------------- */
static int g_step;         /* steps executed so far                            */
static int g_invocations;  /* thread-function invocations observed             */
static int g_current_bad;  /* k_current inside a step did not match a thread   */
static int g_violation;    /* a thread observed an invariant violation         */
static int g_tid[8];       /* tids of the threads the current test spawned     */
static int g_ran_step[8];  /* step number of each tid's last invocation        */

static void note(int id) {
    int tid = k_current();
    (void)id;
    g_invocations++;
    if (tid >= 0 && tid < K_MAX_THREADS) g_ran_step[tid] = g_step + 1;
}

static void reset_driver(void) {
    g_step = 0;
    g_invocations = 0;
    g_current_bad = 0;
    g_violation = 0;
    last_fail[0] = '\0';
    for (int i = 0; i < 8; i++) { g_tid[i] = K_TID_NONE; g_ran_step[i] = 0; }
}

/* Advance one step: 1 = a step ran, 0 = k_run stopped (nothing READY), -1 = violation. */
static int step(void) {
    int before = g_invocations;
    int r = k_run(1);
    if (r < 0) { fail("k_run(1) returned a negative value"); return -1; }
    if (r == 0) return 0;
    if (r != 1) { fail("k_run(1) executed more than one step"); return -1; }
    g_step++;
    if (g_invocations - before != 1) { fail("a step did not invoke exactly one thread"); return -1; }
    return 1;
}

static int run_steps(int n) {
    int done = 0;
    while (done < n) {
        int r = step();
        if (r < 0) return -1;
        if (r == 0) break;
        done++;
    }
    return done;
}

/* ------------------------------------------------------------------ */
/* 1. mutual exclusion, exit, join, queries                            */
/* ------------------------------------------------------------------ */
#define WORKERS 4
#define ROUNDS  3

static int g_lock1;
static int g_counter;
static int g_in_critical;
static int g_worker_rounds[WORKERS];
static int g_exited_count;
static int g_joined_ok;

static void t_worker(void *arg) {
    int id = (int)(long)arg;
    note(id);
    if (k_current() != g_tid[id]) g_current_bad = 1;

    if (g_worker_rounds[id] >= ROUNDS) {
        g_exited_count++;
        k_exit();
        return;
    }
    int r = k_lock_acquire(g_lock1);
    if (r == K_PENDING) return;
    if (r != 0) { g_violation = 1; k_exit(); return; }

    if (g_in_critical != 0) g_violation = 1;   /* mutual exclusion probe */
    g_in_critical = 1;
    g_counter++;
    g_in_critical = 0;

    if (k_lock_release(g_lock1) != 0) g_violation = 1;
    g_worker_rounds[id]++;
}

static void t_joiner1(void *arg) {
    (void)arg;
    note(4);
    if (k_current() != g_tid[4]) g_violation = 1;
    int r = k_join(g_tid[1]);
    if (r == K_PENDING) return;
    if (r != 0) { g_violation = 1; k_exit(); return; }
    g_joined_ok = 1;
    k_exit();
}

static int test_basic_mutual_exclusion(void) {
    reset_driver();
    memset(g_worker_rounds, 0, sizeof g_worker_rounds);
    g_counter = 0; g_in_critical = 0; g_exited_count = 0; g_joined_ok = 0;

    k_init();
    g_lock1 = k_lock_create();
    if (g_lock1 == K_HANDLE_NONE) return fail("k_lock_create failed");
    for (int i = 0; i < WORKERS; i++) {
        g_tid[i] = k_spawn(t_worker, (void *)(long)i);
        if (g_tid[i] == K_TID_NONE) return fail("k_spawn failed");
    }
    g_tid[4] = k_spawn(t_joiner1, NULL);
    if (g_tid[4] == K_TID_NONE) return fail("k_spawn failed for the joiner");

    if (k_state(g_tid[0]) != K_READY) return fail("a fresh thread is not K_READY");
    if (k_state(-1) != K_UNUSED || k_state(K_MAX_THREADS) != K_UNUSED)
        return fail("an unknown tid did not report K_UNUSED");
    if (k_current() != K_TID_NONE) return fail("k_current outside a step is not K_TID_NONE");
    if (k_join(0) != -K_EINVAL) return fail("k_join outside a step did not report -K_EINVAL");
    if (k_lock_acquire(g_lock1) != -K_EINVAL) return fail("k_lock_acquire outside a step did not report -K_EINVAL");

    if (run_steps(300) < 0) return 0;
    if (g_violation) return fail("mutual exclusion, ownership or k_current was violated");
    if (g_current_bad) return fail("k_current inside a step did not match the invoked thread");
    if (g_counter != WORKERS * ROUNDS) return fail("the counter did not reach the expected total");
    for (int i = 0; i < WORKERS; i++)
        if (k_state(g_tid[i]) != K_EXITED) return fail("a worker did not exit after its rounds");
    if (!g_joined_ok) return fail("k_join did not return 0 after the target exited");
    if (k_lock_owner(g_lock1) != K_TID_NONE) return fail("the lock is still owned after every worker exited");
    if (k_lock_destroy(g_lock1) != 0) return fail("k_lock_destroy failed on an idle lock");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 2. FIFO handoff, no barging, yield, release/destroy errors          */
/* ------------------------------------------------------------------ */
static int g_lock2;
static int g_hold;
static char g_order[16];
static int g_order_n;
static int g_err_probe;

static void order_push(char c) { if (g_order_n < 15) g_order[g_order_n++] = c; }

static void t_holder2(void *arg) {
    (void)arg;
    note(0);
    if (g_hold == 0) {
        if (k_lock_acquire(g_lock2) != 0) { g_violation = 1; k_exit(); return; }
    }
    g_hold++;
    if (g_hold < 4) { k_yield(); return; }
    order_push('A');
    if (k_lock_release(g_lock2) != 0) g_violation = 1;
    k_exit();
}

static void t_waiter2(void *arg) {
    char c = (char)(long)arg;
    note(1);
    int r = k_lock_acquire(g_lock2);
    if (r == K_PENDING) return;
    if (r != 0) { g_violation = 1; k_exit(); return; }
    order_push(c);
    if (k_lock_release(g_lock2) != 0) g_violation = 1;
    k_exit();
}

static void t_late2(void *arg) {
    (void)arg;
    note(4);
    if (g_err_probe) {
        g_err_probe = 0;
        if (k_lock_release(g_lock2) != -K_EPERM) g_violation = 1;   /* not the owner */
    }
    int r = k_lock_acquire(g_lock2);
    if (r == K_PENDING) return;
    if (r != 0) { g_violation = 1; k_exit(); return; }
    order_push('D');
    if (k_lock_release(g_lock2) != 0) g_violation = 1;
    k_exit();
}

static int test_lock_fifo_handoff_and_no_barging(void) {
    reset_driver();
    g_hold = 0; g_order_n = 0; g_err_probe = 0;

    k_init();
    g_lock2 = k_lock_create();
    g_tid[0] = k_spawn(t_holder2, NULL);
    g_tid[1] = k_spawn(t_waiter2, (void *)(long)'B');
    g_tid[2] = k_spawn(t_waiter2, (void *)(long)'C');
    if (g_tid[0] < 0 || g_tid[1] < 0 || g_tid[2] < 0) return fail("k_spawn failed");

    if (run_steps(3) < 0) return 0;
    if (k_lock_owner(g_lock2) != g_tid[0]) return fail("the first acquirer does not own the lock");
    if (k_state(g_tid[1]) != K_BLOCKED || k_state(g_tid[2]) != K_BLOCKED)
        return fail("k_lock_acquire on a held lock did not block the callers");

    if (k_lock_destroy(g_lock2) != -K_EBUSY) return fail("k_lock_destroy succeeded on a held lock");

    /* a thread that starts late must queue behind the earlier waiters */
    g_err_probe = 1;
    g_tid[4] = k_spawn(t_late2, NULL);
    if (g_tid[4] < 0) return fail("k_spawn failed for the late thread");
    if (run_steps(2) < 0) return 0;
    if (k_state(g_tid[4]) != K_BLOCKED) return fail("the late thread did not queue on the held lock");

    if (run_steps(80) < 0) return 0;
    if (g_violation) return fail("an ownership or release invariant was violated");
    if (strcmp(g_order, "ABCD") != 0) return fail("lock handoff is not FIFO (expected A,B,C,D)");
    if (k_lock_owner(g_lock2) != K_TID_NONE) return fail("the lock is still owned after everyone released it");
    if (k_lock_destroy(g_lock2) != 0) return fail("k_lock_destroy failed on an idle lock");
    if (k_lock_destroy(g_lock2) != -K_EINVAL) return fail("destroying a destroyed handle did not report -K_EINVAL");
    if (k_lock_create() == K_HANDLE_NONE) return fail("the handle of a destroyed lock was not reusable");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 3. condition variables: wait/signal, no memory of a missing waiter   */
/* ------------------------------------------------------------------ */
static int g_lock3, g_cond3;
static int g_sleeper_done;
static int g_signal_step;
static int g_wake_step;
static int g_late_signal_note;

static int g_sleeper_waiting;
static int g_signaller_phase;

static void t_sleeper3(void *arg) {
    (void)arg;
    note(0);
    if (!g_sleeper_waiting) {                       /* one action per step */
        int r = k_lock_acquire(g_lock3);
        if (r == K_PENDING) return;
        if (r != 0) { g_violation = 1; k_exit(); return; }
        g_sleeper_waiting = 1;
        return;
    }
    int r = k_cond_wait(g_cond3, g_lock3);
    if (r == K_PENDING) return;
    if (r != 0) { g_violation = 1; k_exit(); return; }
    g_wake_step = g_step;
    if (k_lock_owner(g_lock3) != k_current()) g_violation = 1;  /* wait returns owning the lock */
    if (k_lock_release(g_lock3) != 0) g_violation = 1;
    g_sleeper_done = 1;
    k_exit();
}

static void t_signaller3(void *arg) {
    (void)arg;
    note(1);
    if (g_signaller_phase == 0) {
        g_signaller_phase = 1;
        if (k_lock_acquire(g_lock3) != 0) { g_violation = 1; k_exit(); }
        return;
    }
    if (g_signaller_phase == 1) {
        g_signaller_phase = 2;
        if (k_cond_signal(g_cond3) != 0) g_violation = 1;
        g_signal_step = g_step;
        return;
    }
    if (k_lock_release(g_lock3) != 0) g_violation = 1;
    k_exit();
}

static void t_latewaiter3(void *arg) {
    (void)arg;
    note(2);
    int r = k_lock_acquire(g_lock3);
    if (r == K_PENDING) return;
    if (r != 0) { g_violation = 1; k_exit(); return; }
    r = k_cond_wait(g_cond3, g_lock3);
    if (r == K_PENDING) return;               /* no signal received: must stay blocked */
    if (r != 0) { g_violation = 1; k_exit(); return; }
    g_late_signal_note = 1;
    if (k_lock_release(g_lock3) != 0) g_violation = 1;
    k_exit();
}

static int test_condvar_wait_signal(void) {
    reset_driver();
    g_sleeper_done = 0; g_signal_step = -1; g_wake_step = -1; g_late_signal_note = 0;
    g_sleeper_waiting = 0; g_signaller_phase = 0;

    k_init();
    g_lock3 = k_lock_create();
    g_cond3 = k_cond_create();
    if (g_lock3 == K_HANDLE_NONE || g_cond3 == K_HANDLE_NONE) return fail("create failed");

    /* a non-owner must not be able to wait */
    g_tid[2] = k_spawn(t_latewaiter3, NULL);
    if (run_steps(1) < 0) return 0;                    /* late waiter grabs the lock */
    if (run_steps(1) < 0) return 0;                    /* it waits and blocks */
    if (k_state(g_tid[2]) != K_BLOCKED) return fail("k_cond_wait did not block the caller");
    k_init();                                          /* start the real scenario */

    g_lock3 = k_lock_create();
    g_cond3 = k_cond_create();
    g_tid[0] = k_spawn(t_sleeper3, NULL);
    if (run_steps(1) < 0) return 0;                    /* sleeper takes the lock */
    if (run_steps(1) < 0) return 0;                    /* sleeper waits: releases + blocks */
    if (k_state(g_tid[0]) != K_BLOCKED) return fail("k_cond_wait did not block the caller");
    if (k_lock_owner(g_lock3) != K_TID_NONE) return fail("k_cond_wait did not release the lock");

    g_tid[1] = k_spawn(t_signaller3, NULL);
    if (run_steps(1) < 0) return 0;                    /* signaller acquires */
    if (run_steps(1) < 0) return 0;                    /* signaller signals */
    if (k_state(g_tid[0]) != K_BLOCKED)
        return fail("the signalled waiter was not kept waiting for the lock to be released");
    if (run_steps(1) < 0) return 0;                    /* signaller releases: handoff */
    if (run_steps(1) < 0) return 0;                    /* the waiter resumes and returns */
    if (!g_sleeper_done) return fail("the signalled waiter did not return from k_cond_wait");
    if (g_wake_step <= g_signal_step) return fail("the waiter returned before the signal was sent");
    if (g_violation) return fail("a condition-variable invariant was violated");

    /* a signal with no waiter must not be remembered */
    if (k_cond_signal(g_cond3) != 0) return fail("k_cond_signal with no waiter did not return 0");
    g_tid[3] = k_spawn(t_latewaiter3, NULL);
    if (run_steps(30) < 0) return 0;
    if (g_late_signal_note) return fail("a condition signal was remembered and woke a later waiter");
    if (k_state(g_tid[3]) != K_BLOCKED) return fail("a waiter with no signal did not stay blocked");
    if (k_lock_owner(g_lock3) != K_TID_NONE) return fail("the waiting thread did not release the lock");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 4. broadcast, FIFO order among waiters                              */
/* ------------------------------------------------------------------ */
static int g_lock4, g_cond4;
static char g_wake_order[8];
static int g_wake_n;

static void t_bwaiter(void *arg) {
    char c = (char)(long)arg;
    note(0);
    int r = k_lock_acquire(g_lock4);
    if (r == K_PENDING) return;
    if (r != 0) { g_violation = 1; k_exit(); return; }
    r = k_cond_wait(g_cond4, g_lock4);
    if (r == K_PENDING) return;
    if (r != 0) { g_violation = 1; k_exit(); return; }
    if (g_wake_n < 7) g_wake_order[g_wake_n++] = c;
    if (k_lock_owner(g_lock4) != k_current()) g_violation = 1;
    if (k_lock_release(g_lock4) != 0) g_violation = 1;
    k_exit();
}

static void t_bsignaller(void *arg) {
    (void)arg;
    note(2);
    int r = k_lock_acquire(g_lock4);
    if (r == K_PENDING) return;
    if (r != 0) { g_violation = 1; k_exit(); return; }
    if (k_cond_broadcast(g_cond4) != 0) g_violation = 1;
    if (k_lock_release(g_lock4) != 0) g_violation = 1;
    k_exit();
}

static int test_condvar_broadcast_and_order(void) {
    reset_driver();
    g_wake_n = 0;

    k_init();
    g_lock4 = k_lock_create();
    g_cond4 = k_cond_create();
    if (g_lock4 == K_HANDLE_NONE || g_cond4 == K_HANDLE_NONE) return fail("create failed");

    g_tid[0] = k_spawn(t_bwaiter, (void *)(long)'X');
    g_tid[1] = k_spawn(t_bwaiter, (void *)(long)'Y');
    if (run_steps(4) < 0) return 0;                    /* both waiters queue on the condvar */
    if (k_state(g_tid[0]) != K_BLOCKED || k_state(g_tid[1]) != K_BLOCKED)
        return fail("the broadcast waiters did not block");

    g_tid[2] = k_spawn(t_bsignaller, NULL);
    if (run_steps(80) < 0) return 0;
    if (g_violation) return fail("a broadcast invariant was violated");
    if (g_wake_n != 2) return fail("broadcast did not wake both waiters");
    if (strcmp(g_wake_order, "XY") != 0) return fail("broadcast did not wake the waiters in FIFO order");
    if (k_lock_owner(g_lock4) != K_TID_NONE) return fail("the lock is still owned after the broadcast");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 5. join semantics and an observable deadlock                        */
/* ------------------------------------------------------------------ */
static int g_lockA, g_lockB;
static int g_short_steps;
static int g_join_result;
static int g_join_woke_step;

static void t_short(void *arg) {
    (void)arg;
    note(0);
    if (g_short_steps < 5) { g_short_steps++; k_yield(); return; }
    k_exit();
}

static void t_joiner5(void *arg) {
    (void)arg;
    note(1);
    int r = k_join(g_tid[0]);
    if (r == K_PENDING) return;
    g_join_result = r;
    g_join_woke_step = g_step;
    k_exit();
}

static void t_badjoin(void *arg) {
    (void)arg;
    note(2);
    if (k_join(k_current()) != -K_EINVAL) g_violation = 1;   /* joining itself */
    if (k_join(K_MAX_THREADS) != -K_EINVAL) g_violation = 1; /* out of range */
    if (k_join(7) != -K_EINVAL) g_violation = 1;             /* never spawned */
    k_exit();
}

static int g_dl_phase[2];   /* one phase per thread: 0 = A-first, 1 = B-first */

static void t_lockA_first(void *arg) {
    (void)arg;
    note(0);
    if (g_dl_phase[0] == 0) {                    /* one acquire per step */
        g_dl_phase[0] = 1;
        if (k_lock_acquire(g_lockA) != 0) { g_violation = 1; k_exit(); }
        return;
    }
    if (g_dl_phase[0] == 1) {
        g_dl_phase[0] = 2;
        int r = k_lock_acquire(g_lockB);
        if (r == K_PENDING) return;              /* deadlocked here */
        if (r != 0) { g_violation = 1; k_exit(); }
        return;
    }
    k_exit();
}

static void t_lockB_first(void *arg) {
    (void)arg;
    note(1);
    if (g_dl_phase[1] == 0) {
        g_dl_phase[1] = 1;
        if (k_lock_acquire(g_lockB) != 0) { g_violation = 1; k_exit(); }
        return;
    }
    if (g_dl_phase[1] == 1) {
        g_dl_phase[1] = 2;
        int r = k_lock_acquire(g_lockA);
        if (r == K_PENDING) return;              /* deadlocked here */
        if (r != 0) { g_violation = 1; k_exit(); }
        return;
    }
    k_exit();
}

static int test_deadlock_and_join(void) {
    reset_driver();
    g_short_steps = 0; g_join_result = -1; g_join_woke_step = -1;

    k_init();
    g_tid[0] = k_spawn(t_short, NULL);
    g_tid[1] = k_spawn(t_joiner5, NULL);
    if (run_steps(2) < 0) return 0;
    if (k_state(g_tid[1]) != K_BLOCKED) return fail("k_join on a running thread did not block the caller");
    if (run_steps(1) < 0) return 0;
    if (k_state(g_tid[0]) == K_EXITED) return fail("the short thread exited too early");
    if (k_state(g_tid[1]) != K_BLOCKED) return fail("the joiner woke before its target exited");
    if (run_steps(30) < 0) return 0;
    if (k_state(g_tid[0]) != K_EXITED) return fail("the short thread did not exit");
    if (g_join_result != 0) return fail("k_join did not return 0 after the target exited");
    if (g_join_woke_step < 0) return fail("the joiner never completed");

    g_tid[2] = k_spawn(t_badjoin, NULL);
    if (run_steps(30) < 0) return 0;
    if (g_violation) return fail("join error semantics were violated");

    /* two-lock deadlock: both threads block and the kernel must stop */
    k_init();
    g_dl_phase[0] = 0;
    g_dl_phase[1] = 0;
    g_lockA = k_lock_create();
    g_lockB = k_lock_create();
    if (g_lockA == K_HANDLE_NONE || g_lockB == K_HANDLE_NONE) return fail("create failed");
    int a = k_spawn(t_lockA_first, NULL);
    int b = k_spawn(t_lockB_first, NULL);
    if (run_steps(50) < 0) return 0;
    if (k_state(a) != K_BLOCKED || k_state(b) != K_BLOCKED)
        return fail("the deadlocked threads are not both blocked");
    if (k_lock_owner(g_lockA) != a || k_lock_owner(g_lockB) != b)
        return fail("the deadlock did not leave each lock with its owner");
    if (k_run(10) != 0) return fail("k_run made progress although every thread was blocked");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 6. randomized workload with per-step invariants                     */
/* ------------------------------------------------------------------ */
#define RW_THREADS 5
#define RW_ROUNDS  12
#define RW_TOTAL_STEPS 1500

static int g_rw_lock, g_rw_cond;
static int g_rw_in_critical;
static int g_rw_counter;
static int g_rw_my_count[RW_THREADS];
static int g_rw_exited;
static unsigned long long g_rng = 0x243F6A8885A308D3ULL;

static unsigned rng_next(void) {
    g_rng = g_rng * 6364136223846793005ULL + 1442695040888963407ULL;
    return (unsigned)(g_rng >> 33);
}

static int g_rw_work_done[RW_THREADS];

static void t_random(void *arg) {
    int id = (int)(long)arg;
    note(id);
    if (k_current() != g_tid[id]) g_current_bad = 1;

    if (g_rw_my_count[id] >= RW_ROUNDS) {
        g_rw_exited++;
        k_exit();
        return;
    }
    int r = k_lock_acquire(g_rw_lock);
    if (r == K_PENDING) return;
    if (r != 0) { g_violation = 1; k_exit(); return; }

    if (!g_rw_work_done[id]) {                       /* once per round, even across a wait */
        if (g_rw_in_critical != 0) g_violation = 1;  /* mutual exclusion probe */
        g_rw_in_critical = 1;
        g_rw_counter++;
        g_rw_in_critical = 0;
        g_rw_work_done[id] = 1;

        switch (rng_next() % 6) {
            case 0: (void)k_cond_signal(g_rw_cond); break;
            case 1: (void)k_cond_broadcast(g_rw_cond); break;
            case 2:
                r = k_cond_wait(g_rw_cond, g_rw_lock);
                if (r == K_PENDING) return;          /* still blocked: the lock was released */
                if (r != 0) { g_violation = 1; k_exit(); return; }
                if (k_lock_owner(g_rw_lock) != k_current()) g_violation = 1;
                break;
            default: k_yield(); break;
        }
    }
    if (k_lock_release(g_rw_lock) != 0) g_violation = 1;
    g_rw_work_done[id] = 0;
    g_rw_my_count[id]++;
}

static int test_randomized_invariants(void) {
    reset_driver();
    memset(g_rw_my_count, 0, sizeof g_rw_my_count);
    memset(g_rw_work_done, 0, sizeof g_rw_work_done);
    g_rw_in_critical = 0; g_rw_counter = 0; g_rw_exited = 0;

    k_init();
    g_rw_lock = k_lock_create();
    g_rw_cond = k_cond_create();
    if (g_rw_lock == K_HANDLE_NONE || g_rw_cond == K_HANDLE_NONE) return fail("create failed");

    for (int i = 0; i < RW_THREADS; i++) {
        g_tid[i] = k_spawn(t_random, (void *)(long)i);
        if (g_tid[i] == K_TID_NONE) return fail("k_spawn failed");
    }

    int steps = 0;
    for (int i = 0; i < RW_TOTAL_STEPS; i++) {
        int before = g_invocations;
        int r = k_run(1);
        if (r < 0) return fail("k_run(1) returned a negative value");
        if (r == 0) break;
        if (r != 1) return fail("k_run(1) executed more than one step");
        steps++;
        if (g_invocations - before != 1) return fail("a step did not invoke exactly one thread");
        if (g_violation) return fail("a randomized-workload invariant was violated");
        if (g_rw_in_critical != 0) return fail("a critical section was left active across a step");
        int owner = k_lock_owner(g_rw_lock);
        if (owner != K_TID_NONE) {
            int st = k_state(owner);
            if (st != K_READY && st != K_BLOCKED)
                return fail("a lock is owned by a thread that is neither READY nor BLOCKED");
        }
    }

    /* drain: wake any remaining condition-variable waiter, then finish */
    for (int i = 0; i < 400 && g_rw_exited < RW_THREADS; i++) {
        if (k_run(1) == 0) (void)k_cond_broadcast(g_rw_cond);  /* allowed from the driver */
    }
    if (g_violation) return fail("a randomized-workload invariant was violated while draining");
    if (g_current_bad) return fail("k_current inside a step did not match the invoked thread");
    if (g_rw_exited != RW_THREADS) return fail("not every randomized worker exited");
    if (g_rw_counter != RW_THREADS * RW_ROUNDS) return fail("the workload counter does not match the expected total");
    if (k_lock_owner(g_rw_lock) != K_TID_NONE) return fail("the lock is still owned after every worker exited");
    if (steps == 0) return fail("the randomized workload executed no steps");
    return 1;
}

int main(int argc, char **argv) {
    if (argc > 1) {
        unsigned long long seed = (unsigned long long)strtoull(argv[1], NULL, 0);
        if (seed != 0) g_rng = seed;
    }

    struct {
        const char *name;
        int (*fn)(void);
    } tests[] = {
        {"basic_mutual_exclusion", test_basic_mutual_exclusion},
        {"lock_fifo_handoff_and_no_barging", test_lock_fifo_handoff_and_no_barging},
        {"condvar_wait_signal", test_condvar_wait_signal},
        {"condvar_broadcast_and_order", test_condvar_broadcast_and_order},
        {"deadlock_and_join", test_deadlock_and_join},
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
