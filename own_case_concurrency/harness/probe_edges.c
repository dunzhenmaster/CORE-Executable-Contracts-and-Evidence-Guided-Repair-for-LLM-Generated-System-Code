/*
 * Per-check edge probe for the deterministic cooperative kernel (T4).
 *
 * harness/test_hidden.c stops a test at its first failing check (codebook v1.5
 * R11), so a fault masked behind an earlier one would stay invisible. This probe
 * checks the contract's rules independently. Prints "PASS/FAIL <check>" lines.
 *
 * Build: gcc -O1 -g probe_edges.c <kernel.c> -o probe
 */
#include <stdio.h>
#include <string.h>

#include "kernel.h"

static int g_violation;
static int g_order[16];
static int g_order_n;
static int g_tids[8];

#define CHECK(name, cond) printf("%s %s\n", (cond) ? "PASS" : "FAIL", name)

static void push(int v) { if (g_order_n < 15) g_order[g_order_n++] = v; }

/* ---- helper threads ---------------------------------------------------- */
static void t_exit_now(void *arg) { (void)arg; k_exit(); }

static void t_counter(void *arg) {          /* acquire, note the owner, release, exit */
    (void)arg;
    int r = k_lock_acquire(0);
    if (r == K_PENDING) return;
    if (r != 0) { g_violation = 1; k_exit(); return; }
    push(k_current());
    if (k_lock_owner(0) != k_current()) g_violation = 1;
    if (k_lock_release(0) != 0) g_violation = 1;
    k_exit();
}

static void t_hold_then_release(void *arg) {  /* holds for 2 steps, then releases */
    static int n;
    (void)arg;
    if (n == 0) { n = 1; if (k_lock_acquire(0) != 0) { g_violation = 1; k_exit(); } return; }
    n = 2;
    if (k_lock_release(0) != 0) g_violation = 1;
    k_exit();
}

static void t_yielder(void *arg) {          /* marks its turn and yields */
    (void)arg;
    push((int)(long)arg);
    k_yield();
    if (g_order_n > 8) k_exit();
}

static void t_cond_waiter(void *arg) {
    (void)arg;
    int r = k_lock_acquire(0);
    if (r == K_PENDING) return;
    if (r != 0) { g_violation = 1; k_exit(); return; }
    r = k_cond_wait(0, 0);
    if (r == K_PENDING) return;
    if (r != 0) { g_violation = 1; k_exit(); return; }
    if (k_lock_owner(0) != k_current()) g_violation = 1;
    push(100 + k_current());
    if (k_lock_release(0) != 0) g_violation = 1;
    k_exit();
}

static void t_join_target(void *arg) {       /* runs 3 steps then exits */
    static int n;
    (void)arg;
    if (++n >= 3) k_exit();
}

static void t_joiner(void *arg) {
    (void)arg;
    int r = k_join(g_tids[0]);
    if (r == K_PENDING) return;
    if (r != 0) g_violation = 1;
    push(200);
    k_exit();
}

static void t_bad_join(void *arg) {
    (void)arg;
    if (k_join(k_current()) != -K_EINVAL) g_violation = 1;
    if (k_join(7) != -K_EINVAL) g_violation = 1;
    k_exit();
}

static void t_cond_dont_own(void *arg) {     /* waits without the lock */
    (void)arg;
    if (k_cond_wait(0, 0) != -K_EINVAL) g_violation = 1;
    k_exit();
}

int main(void) {
    memset(g_order, 0, sizeof g_order);

    /* 1: spawn / state / slot reuse / validation */
    k_init();
    g_violation = 0;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        g_tids[i] = k_spawn(t_yielder, (void *)(long)i);
        if (g_tids[i] == K_TID_NONE) { CHECK("spawn_fills_the_table", 0); break; }
    }
    CHECK("spawn_fills_the_table", g_tids[K_MAX_THREADS - 1] != K_TID_NONE);
    CHECK("spawn_rejects_when_full", k_spawn(t_yielder, NULL) == K_TID_NONE);
    CHECK("spawn_rejects_null_fn", k_spawn(NULL, NULL) == K_TID_NONE);
    CHECK("state_unknown_tid_is_unused", k_state(-1) == K_UNUSED && k_state(K_MAX_THREADS) == K_UNUSED);
    CHECK("state_fresh_thread_is_ready", k_state(g_tids[0]) == K_READY);
    CHECK("current_outside_step_is_none", k_current() == K_TID_NONE);
    if (k_run(8) < 0) { CHECK("run_executes_steps", 0); } else { CHECK("run_executes_steps", 1); }
    CHECK("spawn_reuses_exited_slot", k_state(g_tids[0]) != K_TID_NONE);

    /* 2: run semantics */
    k_init();
    CHECK("run_negative_rejected", k_run(-1) == -1);
    CHECK("run_with_no_threads_returns_zero", k_run(5) == 0);
    g_tids[0] = k_spawn(t_exit_now, NULL);
    CHECK("run_reports_executed_steps", k_run(3) == 1);
    CHECK("run_stops_with_nothing_ready", k_run(3) == 0);
    k_exit();
    CHECK("exit_outside_step_harmless", k_current() == K_TID_NONE);

    /* 3: lock basics */
    k_init();
    g_order_n = 0; g_violation = 0;
    int lk = k_lock_create();
    CHECK("lock_create_ok", lk == 0);
    CHECK("acquire_invalid_handle", k_lock_acquire(5) == -K_EINVAL);
    CHECK("acquire_outside_step", k_lock_acquire(lk) == -K_EINVAL);
    CHECK("owner_of_free_lock_is_none", k_lock_owner(lk) == K_TID_NONE);
    CHECK("release_without_owner_denied", k_lock_release(lk) < 0);   /* outside a step this need not be -K_EPERM */

    g_tids[0] = k_spawn(t_hold_then_release, NULL);
    g_tids[1] = k_spawn(t_counter, NULL);
    g_tids[2] = k_spawn(t_counter, NULL);
    k_run(3);
    CHECK("acquire_takes_a_free_lock", k_lock_owner(lk) == g_tids[0]);
    CHECK("held_lock_blocks_others", k_state(g_tids[1]) == K_BLOCKED && k_state(g_tids[2]) == K_BLOCKED);
    CHECK("destroy_busy_while_held", k_lock_destroy(lk) == -K_EBUSY);
    k_run(40);
    CHECK("handoff_is_fifo", g_order_n == 2 && g_order[0] == g_tids[1] && g_order[1] == g_tids[2]);
    CHECK("no_ownership_violation", g_violation == 0);
    CHECK("lock_free_at_end", k_lock_owner(lk) == K_TID_NONE);
    CHECK("destroy_idle_lock", k_lock_destroy(lk) == 0);
    CHECK("destroyed_handle_invalid", k_lock_destroy(lk) == -K_EINVAL);
    CHECK("handle_is_reusable", k_lock_create() == lk);

    /* 4: condition variables */
    k_init();
    g_order_n = 0; g_violation = 0;
    lk = k_lock_create();
    int cv = k_cond_create();
    CHECK("cond_create_ok", cv == 0);
    CHECK("cond_wait_without_lock_denied", k_cond_wait(cv, lk) == -K_EINVAL);
    CHECK("cond_signal_no_waiter_is_noop", k_cond_signal(cv) == 0);
    g_tids[0] = k_spawn(t_cond_waiter, NULL);
    g_tids[1] = k_spawn(t_cond_waiter, NULL);
    g_tids[2] = k_spawn(t_cond_dont_own, NULL);
    k_run(6);                              /* both waiters queue on the condvar */
    CHECK("cond_waiters_are_blocked", k_state(g_tids[0]) == K_BLOCKED && k_state(g_tids[1]) == K_BLOCKED);
    CHECK("cond_destroy_busy_with_waiters", k_cond_destroy(cv) == -K_EBUSY);
    k_run(1);                              /* the non-owner probe thread runs */
    CHECK("cond_waiter_needs_no_owner_violation", g_violation == 0);
    CHECK("cond_signal_wakes_only_one", (k_cond_signal(cv) == 0) && (k_run(40) >= 0) && g_order_n == 1);
    CHECK("cond_broadcast_wakes_the_rest", (k_cond_broadcast(cv) == 0) && (k_run(40) >= 0) && g_order_n == 2);
    CHECK("cond_wakeup_order_is_fifo", g_order_n == 2 && g_order[0] == 100 + g_tids[0] && g_order[1] == 100 + g_tids[1]);
    CHECK("cond_waiter_owns_lock_on_return", g_violation == 0);
    CHECK("lock_free_after_waiters", k_lock_owner(lk) == K_TID_NONE);

    /* 5: join */
    k_init();
    g_order_n = 0; g_violation = 0;
    g_tids[0] = k_spawn(t_join_target, NULL);
    g_tids[1] = k_spawn(t_joiner, NULL);
    k_run(2);
    CHECK("join_blocks_until_exit", k_state(g_tids[1]) == K_BLOCKED);
    k_run(30);
    CHECK("join_completes_after_exit", g_order_n == 1 && g_order[0] == 200);
    g_tids[2] = k_spawn(t_bad_join, NULL);
    k_run(20);
    CHECK("join_self_and_unknown_denied", g_violation == 0);

    return 0;
}
