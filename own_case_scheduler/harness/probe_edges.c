/*
 * Per-check edge probe for the mini scheduler task (T2).
 *
 * Unlike harness/test_hidden.c (which aborts a test at its first failing check),
 * this probe checks every documented edge independently so that a fault masked by
 * an earlier failure can still be observed. Used by the experimenter when coding
 * cases, and to cross-check the hidden suite's coverage.
 *
 * Build: gcc -O1 -g -I <artifact-dir> probe_edges.c <artifact>.c -o probe
 * Prints one "PASS <check>" / "FAIL <check>" line per check.
 */
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "scheduler.h"

static int g_inv;
static int g_tick;

static int adv(void) { /* advance one tick; return invocations (0/1), -1 on violation */
    int before = g_inv;
    g_tick++;
    int r = sched_run(1);
    if (r == 0) {
        g_tick--;
        return 0;
    }
    if (r != 1) {
        g_tick--;
        return -1;
    }
    return g_inv - before;
}

#define CHECK(name, cond) printf("%s %s\n", (cond) ? "PASS" : "FAIL", name)

static int hold_cells[64];
static int one_cell;
static int c_once, g_once_steps;
static int c_stepper, g_step_stage;
static int c_sleeper;
static unsigned g_sleep_n;
static int rec_order[8], rec_n;

static void t_hold(void *a) {
    (void)a;
    g_inv++;
}
static void t_once(void *a) {
    (void)a;
    g_inv++;
    g_once_steps++;
    sched_exit();
}
static void t_stepper(void *a) {
    (void)a;
    g_inv++;
    g_step_stage++;
    if (g_step_stage == 1)
        sched_sleep(2);
    else if (g_step_stage == 2)
        sched_sleep(0);
    else
        sched_exit();
}
static void t_sleeper(void *a) {
    (void)a;
    g_inv++;
    sched_sleep(g_sleep_n);
}
static void t_rec(void *a) {
    (void)a;
    g_inv++;
    if (rec_n < 8) rec_order[rec_n++] = sched_current();
    sched_exit();
}

int main(void) {
    int d, r;

    /* 1-3: spawn validation */
    sched_init();
    CHECK("prio_below_range_rejected", sched_spawn(t_hold, NULL, SCHED_PRIO_MIN - 1) == SCHED_TID_NONE);
    CHECK("prio_above_range_rejected", sched_spawn(t_hold, NULL, SCHED_PRIO_MAX + 1) == SCHED_TID_NONE);
    CHECK("null_fn_rejected", sched_spawn(NULL, NULL, 1) == SCHED_TID_NONE);

    /* 4: capacity and slot reuse */
    sched_init();
    g_inv = 0;
    g_once_steps = 0;
    c_once = sched_spawn(t_once, NULL, 0);
    for (int i = 1; i < SCHED_MAX_TASKS; i++) (void)sched_spawn(t_hold, &hold_cells[i], 0);
    CHECK("capacity_65th_rejected", sched_spawn(t_hold, &one_cell, 0) == SCHED_TID_NONE);
    d = adv();
    int zstate = sched_state(c_once); /* must be read before the slot is reused */
    r = sched_spawn(t_hold, &one_cell, 2);
    CHECK("slot_reuse_after_exit", c_once > 0 && d == 1 && zstate == SCHED_ZOMBIE && r > 0);
    CHECK("only_one_slot_freed", sched_spawn(t_hold, &hold_cells[0], 2) == SCHED_TID_NONE);

    /* 5-7: run() semantics */
    sched_init();
    CHECK("run_zero_ticks_with_no_tasks", sched_run(10) == 0);
    sched_init();
    g_inv = 0;
    g_once_steps = 0;
    c_once = sched_spawn(t_once, NULL, 1);
    (void)adv();
    CHECK("run_stops_when_nothing_live", sched_run(5) == 0);
    sched_init();
    CHECK("run_negative_rejected", sched_run(-1) == -1);
    CHECK("run_zero_budget", sched_run(0) == 0);

    /* 8: calling sleep outside a task */
    sched_init();
    CHECK("sleep_outside_task_rejected", sched_sleep(1) == -1);

    /* 9: sleeping task timing (sleep(2), sleep(0)) */
    sched_init();
    g_inv = 0;
    g_step_stage = 0;
    c_stepper = sched_spawn(t_stepper, NULL, 1);
    int s1 = adv(); /* tick 1: stage 1 -> sleep(2) */
    int s2 = adv(); /* tick 2: must not run */
    int s3 = adv(); /* tick 3: must not run */
    int s4 = adv(); /* tick 4: stage 2 -> sleep(0) */
    int s5 = adv(); /* tick 5: stage 3 -> exit */
    CHECK("sleep_two_skips_exactly_two_ticks", s1 == 1 && s2 == 0 && s3 == 0 && s4 == 1);
    CHECK("sleep_zero_skips_nothing", s5 == 1);

    /* 10: huge sleep must not wrap into "ready immediately" */
    sched_init();
    g_inv = 0;
    g_sleep_n = UINT_MAX;
    c_sleeper = sched_spawn(t_sleeper, NULL, 4);
    (void)adv();
    int st = sched_state(c_sleeper);
    int advanced = sched_run(50);
    CHECK("huge_sleep_does_not_wrap",
          st == SCHED_SLEEPING && advanced == 50 && sched_state(c_sleeper) == SCHED_SLEEPING);

    /* 11: wake semantics */
    sched_init();
    g_inv = 0;
    c_sleeper = sched_spawn(t_hold, NULL, 3);
    CHECK("wake_ready_returns_zero", sched_wake(c_sleeper) == 0);
    CHECK("wake_unknown_returns_zero", sched_wake(9999) == 0 && sched_wake(SCHED_TID_NONE) == 0);
    sched_init();
    g_inv = 0;
    g_sleep_n = 5;
    c_sleeper = sched_spawn(t_sleeper, NULL, 1);
    (void)adv();
    int woken = sched_wake(c_sleeper);
    CHECK("wake_discards_remaining_sleep", woken == 1 && adv() == 1);
    sched_init();
    g_inv = 0;
    g_once_steps = 0;
    c_once = sched_spawn(t_once, NULL, 1);
    (void)adv();
    CHECK("wake_zombie_returns_zero", sched_state(c_once) == SCHED_ZOMBIE && sched_wake(c_once) == 0);

    /* 12: an exited task is never invoked again */
    sched_init();
    g_inv = 0;
    g_once_steps = 0;
    c_once = sched_spawn(t_once, NULL, 1);
    (void)adv();
    (void)sched_run(20);
    CHECK("zombie_never_invoked_again", g_once_steps == 1 && sched_state(c_once) == SCHED_ZOMBIE);

    /* 13: selection order */
    sched_init();
    rec_n = 0;
    int lo = sched_spawn(t_rec, NULL, 1);
    int hi = sched_spawn(t_rec, NULL, 5);
    (void)sched_run(2);
    CHECK("highest_priority_first", rec_n == 2 && rec_order[0] == hi && rec_order[1] == lo);
    sched_init();
    rec_n = 0;
    int f1 = sched_spawn(t_rec, NULL, 3);
    int f2 = sched_spawn(t_rec, NULL, 3);
    (void)sched_run(2);
    CHECK("fifo_among_equal_priority", rec_n == 2 && rec_order[0] == f1 && rec_order[1] == f2);

    /* 14: state queries for invalid ids, and exit outside a task */
    sched_init();
    CHECK("state_invalid_ids_unused",
          sched_state(0) == SCHED_UNUSED && sched_state(SCHED_TID_NONE) == SCHED_UNUSED &&
          sched_state(SCHED_MAX_TASKS + 1) == SCHED_UNUSED && sched_state(100000) == SCHED_UNUSED);
    sched_exit(); /* outside a task: must be harmless */
    CHECK("exit_outside_task_harmless", sched_current() == SCHED_TID_NONE &&
          sched_spawn(t_hold, &one_cell, 1) > 0);

    return 0;
}
