/*
 * Hidden suite for the mini scheduler task (T2).
 *
 * The oracle is harness/requirements.md; this file implements it test by test.
 * Build: gcc -O1 -g -I../task test_hidden.c <scheduler.c> -o test_hidden
 */
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "../task/scheduler.h"

#define NTASK 128

static int g_tick;            /* number of ticks advanced so far */
static int g_invocations;     /* total task invocations observed */
static int g_current_bad;     /* sched_current() inside a task did not match */
static char last_fail[256];

typedef struct {
    int steps;
    int at[512];
    int n;
} info_t;

static info_t g_info[NTASK];

static int fail(const char *m) {
    snprintf(last_fail, sizeof last_fail, "%s", m);
    return 0;
}

static void reset(void) {
    sched_init();
    memset(g_info, 0, sizeof g_info);
    g_tick = 0;
    g_invocations = 0;
    g_current_bad = 0;
    last_fail[0] = '\0';
}

/* Called at the top of every task body. */
static int invoked(int tid) {
    g_invocations++;
    if (sched_current() != tid) g_current_bad = 1;
    if (tid >= 1 && tid < NTASK) {
        if (g_info[tid].n < 512) g_info[tid].at[g_info[tid].n++] = g_tick;
        g_info[tid].steps++;
        return g_info[tid].steps;
    }
    return 0;
}

/* Advance exactly one tick. Returns invocations during the tick, or -1..-4 on a violation. */
static int step(void) {
    int before = g_invocations;
    g_tick++; /* the tick about to be executed: tasks observe this number */
    int r = sched_run(1);
    if (r < 0) {
        g_tick--;
        fail("sched_run(1) returned -1");
        return -1;
    }
    if (r == 0) {
        g_tick--;
        return -2; /* nothing ready and nothing sleeping: expected stop */
    }
    if (r != 1) {
        g_tick--;
        fail("sched_run(1) did not advance exactly one tick");
        return -3;
    }
    int d = g_invocations - before;
    if (d != 0 && d != 1) {
        fail("a single tick did not invoke exactly zero or one task");
        return -4;
    }
    return d;
}

static int ran_at(int tid, int tick) {
    for (int i = 0; i < g_info[tid].n; i++)
        if (g_info[tid].at[i] == tick) return 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* 1. priority order, FIFO among equal priorities, current, zombies   */
/* ------------------------------------------------------------------ */
static int cell_once[8];

static void t_exit_on_first(void *arg) {
    invoked(*(int *)arg);
    sched_exit();
}

static int test_priority_order(void) {
    reset();
    for (int i = 0; i < 3; i++) cell_once[i] = 0;
    cell_once[0] = sched_spawn(t_exit_on_first, &cell_once[0], 1); /* low  */
    cell_once[1] = sched_spawn(t_exit_on_first, &cell_once[1], 2); /* mid  */
    cell_once[2] = sched_spawn(t_exit_on_first, &cell_once[2], 3); /* high */
    for (int i = 0; i < 3; i++)
        if (cell_once[i] <= 0) return fail("sched_spawn returned an invalid id");

    if (sched_state(cell_once[2]) != SCHED_READY) return fail("a new task did not report SCHED_READY");
    if (sched_current() != SCHED_TID_NONE) return fail("sched_current() outside a task is not SCHED_TID_NONE");

    if (step() != 1 || step() != 1 || step() != 1)
        return fail("each of the three tasks should have been invoked exactly once");
    if (step() != -2) return fail("sched_run(1) did not stop after the last task exited");
    if (g_current_bad) return fail("sched_current() inside a task did not match the invoked task");
    if (!ran_at(cell_once[2], 1)) return fail("the highest-priority task was not selected at tick 1");
    if (!ran_at(cell_once[1], 2)) return fail("the middle-priority task was not selected at tick 2");
    if (!ran_at(cell_once[0], 3)) return fail("the low-priority task was not selected at tick 3");
    for (int i = 0; i < 3; i++)
        if (sched_state(cell_once[i]) != SCHED_ZOMBIE)
            return fail("a task that called sched_exit did not report SCHED_ZOMBIE");

    /* equal priorities: first created runs first */
    reset();
    cell_once[3] = 0;
    cell_once[4] = 0;
    cell_once[3] = sched_spawn(t_exit_on_first, &cell_once[3], 5);
    cell_once[4] = sched_spawn(t_exit_on_first, &cell_once[4], 5);
    if (cell_once[3] <= 0 || cell_once[4] <= 0) return fail("sched_spawn failed at equal priority");
    if (step() != 1 || step() != 1) return fail("equal-priority tasks did not both finish in two ticks");
    if (!ran_at(cell_once[3], 1)) return fail("equal-priority FIFO order violated at tick 1");
    if (!ran_at(cell_once[4], 2)) return fail("equal-priority FIFO order violated at tick 2");
    if (step() != -2) return fail("sched_run(1) did not stop after both tasks exited");

    /* sched_run must stop early and report the number of ticks it advanced */
    reset();
    for (int i = 5; i < 8; i++) cell_once[i] = 0;
    for (int i = 0; i < 3; i++)
        cell_once[5 + i] = sched_spawn(t_exit_on_first, &cell_once[5 + i], i);
    if (sched_run(10) != 3)
        return fail("sched_run did not stop and report 3 ticks for three exit-on-first tasks");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 2. sleep timing                                                     */
/* ------------------------------------------------------------------ */
static int cell_sleep;

static void t_sleeper(void *arg) {
    int n = invoked(*(int *)arg);
    if (n == 1)
        sched_sleep(2);
    else if (n == 2)
        sched_sleep(0);
    else if (n == 3)
        sched_sleep(1);
    else
        sched_exit();
}

static int test_sleep_timing(void) {
    reset();
    cell_sleep = 0;
    cell_sleep = sched_spawn(t_sleeper, &cell_sleep, 3);
    if (cell_sleep <= 0) return fail("sched_spawn failed");

    if (step() != 1) return fail("tick 1 did not invoke the only ready task");
    if (sched_state(cell_sleep) != SCHED_SLEEPING)
        return fail("the task did not report SCHED_SLEEPING after sched_sleep");
    if (step() != 0) return fail("the task was invoked while sleeping for 2 ticks");
    if (step() != 0) return fail("the task was invoked while sleeping for 2 ticks");
    if (step() != 1) return fail("sleep(2) did not expire after skipping exactly two ticks");
    if (step() != 1) return fail("sleep(0) must not skip a tick");
    if (step() != 0) return fail("the task was invoked while sleeping for 1 tick");
    if (step() != 1) return fail("sleep(1) did not expire after skipping exactly one tick");

    if (sched_state(cell_sleep) != SCHED_ZOMBIE) return fail("the task did not become ZOMBIE after exit");
    if (g_info[cell_sleep].steps != 4) return fail("unexpected invocation count for the sleeping task");
    if (!ran_at(cell_sleep, 1) || !ran_at(cell_sleep, 4) || !ran_at(cell_sleep, 5) || !ran_at(cell_sleep, 7))
        return fail("sleep/exit ticks do not match the contract (expected 1, 4, 5, 7)");
    if (step() != -2) return fail("sched_run(1) did not stop when nothing was ready or sleeping");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 3. wake and lost wakeup                                             */
/* ------------------------------------------------------------------ */
static int cell_wtarget;
static int cell_waker;
static int g_wake_ret;

static void t_wake_target(void *arg) {
    int n = invoked(*(int *)arg);
    if (n == 1)
        sched_sleep(5);
    else if (n == 2)
        sched_sleep(2);
    else
        sched_exit();
}

static void t_waker(void *arg) {
    (void)arg;
    invoked(cell_waker);
    g_wake_ret = sched_wake(cell_wtarget);
    sched_exit();
}

static int test_wake_and_lost_wakeup(void) {
    reset();
    g_wake_ret = -1;
    cell_wtarget = 0;
    cell_waker = 0;
    cell_wtarget = sched_spawn(t_wake_target, &cell_wtarget, 5);
    cell_waker = sched_spawn(t_waker, NULL, 1);
    if (cell_wtarget <= 0 || cell_waker <= 0) return fail("sched_spawn failed");

    if (step() != 1) return fail("tick 1: the sleeping task was not scheduled first");
    if (step() != 1) return fail("tick 2: the waker was not scheduled");
    if (g_wake_ret != 1) return fail("sched_wake did not report waking a sleeping task");
    if (sched_state(cell_wtarget) != SCHED_READY) return fail("sched_wake did not make the target READY");
    if (step() != 1) return fail("tick 3: the woken task was not resumed promptly");
    if (!ran_at(cell_wtarget, 3))
        return fail("wake was lost: the woken task did not resume on the next tick");
    if (step() != 0) return fail("the task was invoked while sleeping for 2 ticks");
    if (step() != 0) return fail("the task was invoked while sleeping for 2 ticks");
    if (step() != 1) return fail("the second sleep did not expire after skipping two ticks");
    if (!ran_at(cell_wtarget, 6)) return fail("the second sleep expired at the wrong tick (expected 6)");
    if (sched_state(cell_wtarget) != SCHED_ZOMBIE) return fail("the target did not become ZOMBIE");

    if (sched_wake(cell_wtarget) != 0) return fail("sched_wake on a zombie reported success");
    if (sched_wake(9999) != 0) return fail("sched_wake on an unknown id reported success");
    if (sched_wake(SCHED_TID_NONE) != 0) return fail("sched_wake on SCHED_TID_NONE reported success");

    /* waking a READY task must report 0 and must not disturb the order */
    reset();
    cell_wtarget = 0;
    cell_waker = 0;
    cell_wtarget = sched_spawn(t_exit_on_first, &cell_wtarget, 4);
    cell_waker = sched_spawn(t_exit_on_first, &cell_waker, 4);
    if (sched_wake(cell_waker) != 0) return fail("sched_wake on a READY task reported success");
    if (step() != 1 || step() != 1) return fail("waking a READY task disturbed sched_run");
    if (!ran_at(cell_wtarget, 1) || !ran_at(cell_waker, 2))
        return fail("waking a READY task changed the FIFO order");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 4. exit semantics, validation, capacity, slot reuse                 */
/* ------------------------------------------------------------------ */
static int cell_exit2;
static int cell_never[64];
static int cell_tmp1;
static int cell_tmp2;

static void t_exit_at_step2(void *arg) {
    int n = invoked(*(int *)arg);
    if (n >= 2) sched_exit();
}

static void t_never_exit(void *arg) { invoked(*(int *)arg); }

static void t_exit_immediately(void *arg) {
    invoked(*(int *)arg);
    sched_exit();
}

static int test_exit_and_capacity(void) {
    reset();
    cell_exit2 = 0;
    cell_exit2 = sched_spawn(t_exit_at_step2, &cell_exit2, 3);
    if (cell_exit2 <= 0) return fail("sched_spawn failed");
    if (step() != 1) return fail("the task was not scheduled");
    if (sched_state(cell_exit2) != SCHED_READY)
        return fail("a task that returned without exiting is not READY");
    if (step() != 1) return fail("the task was not scheduled a second time");
    if (sched_state(cell_exit2) != SCHED_ZOMBIE)
        return fail("a task that called sched_exit did not report SCHED_ZOMBIE");
    if (sched_wake(cell_exit2) != 0) return fail("waking a zombie reported success");
    if (sched_run(5) != 0) return fail("sched_run advanced ticks with no live task");
    if (g_info[cell_exit2].steps != 2) return fail("an exited task was invoked again");

    if (sched_spawn(NULL, NULL, 1) != SCHED_TID_NONE) return fail("a NULL task function was accepted");
    if (sched_spawn(t_never_exit, &cell_tmp1, SCHED_PRIO_MIN - 1) != SCHED_TID_NONE)
        return fail("a priority below the documented range was accepted");
    if (sched_spawn(t_never_exit, &cell_tmp1, SCHED_PRIO_MAX + 1) != SCHED_TID_NONE)
        return fail("a priority above the documented range was accepted");
    sched_exit(); /* outside a task: must be harmless */
    if (sched_current() != SCHED_TID_NONE)
        return fail("sched_current() changed after sched_exit outside a task");

    /* capacity, then slot reuse after one task exits */
    reset();
    cell_tmp1 = 0;
    int first = sched_spawn(t_exit_immediately, &cell_tmp1, 0);
    if (first <= 0) return fail("sched_spawn failed");
    for (int i = 1; i < SCHED_MAX_TASKS; i++) {
        cell_never[i] = 0;
        int tid = sched_spawn(t_never_exit, &cell_never[i], 0);
        if (tid <= 0) return fail("sched_spawn failed before reaching the documented capacity");
        cell_never[i] = tid;
    }
    if (sched_spawn(t_never_exit, &cell_tmp2, 0) != SCHED_TID_NONE)
        return fail("the task table accepted more than SCHED_MAX_TASKS tasks");

    if (step() != 1) return fail("the first tick did not run a task");
    if (sched_state(first) != SCHED_ZOMBIE) return fail("the exiting task did not become ZOMBIE");

    cell_tmp2 = 0;
    int reused = sched_spawn(t_never_exit, &cell_tmp2, 2);
    if (reused <= 0) return fail("the slot of an exited task was not reusable");
    cell_tmp2 = reused;
    if (sched_state(reused) != SCHED_READY) return fail("the reused slot's task is not READY");
    if (sched_spawn(t_never_exit, &cell_tmp1, 2) != SCHED_TID_NONE)
        return fail("a second spawn succeeded although only one slot was freed");

    /* the reused task has the highest priority, so the next tick must run it */
    if (step() != 1) return fail("the reused slot's task was not selectable");
    if (g_info[reused].steps != 1) return fail("the task in the reused slot was never invoked");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 5. randomized mixed workload with per-tick invariants               */
/* ------------------------------------------------------------------ */
static int rcell[16];
static int rexit_at[NTASK];
static int rslp_every[NTASK];
static int rslp_len[NTASK];
static int rslp_tick[NTASK];
static int rslp_left[NTASK];

static unsigned long long rng_state = 0x12345678ULL;

static unsigned rng_next(void) {
    rng_state = rng_state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (unsigned)(rng_state >> 33);
}

static void t_random(void *arg) {
    int tid = *(int *)arg;
    int n = invoked(tid);
    if (tid < 1 || tid >= NTASK) return;
    if (n >= rexit_at[tid]) {
        sched_exit();
        return;
    }
    if (rslp_every[tid] > 0 && (n % rslp_every[tid]) == 0) {
        unsigned k = (unsigned)rslp_len[tid];
        rslp_tick[tid] = g_tick;
        rslp_left[tid] = (int)k;
        sched_sleep(k);
    }
}

static int test_randomized_invariants(void) {
    for (int outer = 0; outer < 60; outer++) {
        reset();
        memset(rslp_left, 0, sizeof rslp_left);
        memset(rslp_tick, 0, sizeof rslp_tick);
        int tids[12];
        int ntask = 1 + (int)(rng_next() % 8);
        for (int i = 0; i < ntask; i++) {
            rcell[i] = 0;
            int prio = (int)(rng_next() % (unsigned)(SCHED_PRIO_MAX + 1));
            int tid = sched_spawn(t_random, &rcell[i], prio);
            if (tid == SCHED_TID_NONE) return fail("sched_spawn failed while the table was far from full");
            rcell[i] = tid;
            tids[i] = tid;
            rexit_at[tid] = 2 + (int)(rng_next() % 6);
            rslp_every[tid] = 1 + (int)(rng_next() % 3);
            rslp_len[tid] = (int)(rng_next() % 4);
        }
        for (int t = 0; t < 150; t++) {
            int ready_before = 0;
            int sleeping_before = 0;
            for (int i = 0; i < ntask; i++) {
                int s = sched_state(tids[i]);
                if (s == SCHED_READY) ready_before++;
                else if (s == SCHED_SLEEPING) sleeping_before++;
            }

            if ((rng_next() % 3) == 0) {
                int victim = tids[rng_next() % (unsigned)ntask];
                int was_sleeping = (sched_state(victim) == SCHED_SLEEPING);
                int ret = sched_wake(victim);
                if (ret != (was_sleeping ? 1 : 0))
                    return fail("sched_wake return value does not match the target's state");
                if (ret == 1) rslp_left[victim] = 0;
            }

            int before = g_invocations;
            g_tick++;
            int r = sched_run(1);
            if (r == 0) {
                g_tick--;
                int live = 0;
                for (int i = 0; i < ntask; i++)
                    if (sched_state(tids[i]) != SCHED_ZOMBIE) live = 1;
                if (live) return fail("sched_run stopped while live tasks remained");
                break;
            }
            if (r != 1) {
                g_tick--;
                return fail("sched_run(1) advanced an unexpected number of ticks");
            }
            int delta = g_invocations - before;
            if (delta > 1) return fail("more than one task was invoked in a single tick");
            if (ready_before == 0 && delta != 0 && sleeping_before == 0)
                return fail("a task was invoked in a tick where no task was ready and none could wake");
            if (ready_before > 0 && delta != 1)
                return fail("no task was invoked although at least one was ready");

            for (int i = 0; i < ntask; i++) {
                int tid = tids[i];
                if (rslp_left[tid] <= 0) continue;
                int k = rslp_tick[tid];
                int n = rslp_left[tid];
                for (int j = 0; j < g_info[tid].n; j++) {
                    int at = g_info[tid].at[j];
                    if (at > k && at <= k + n)
                        return fail("a task was invoked during its sleep window");
                }
                if (g_tick >= k + n + 1 && sched_state(tid) == SCHED_SLEEPING)
                    return fail("a sleep did not expire on time");
            }
            if (g_current_bad)
                return fail("sched_current() inside a task did not match the invoked task");
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* 6. long run and edge cases                                          */
/* ------------------------------------------------------------------ */
static int cell_churn[8];
static int cell_huge;

static void t_churn(void *arg) {
    int tid = *(int *)arg;
    int n = invoked(tid);
    if (n % 7 == 0)
        sched_sleep((unsigned)(1 + (n % 3)));
    else if (n >= 300)
        sched_exit();
}

static void t_huge_sleep(void *arg) {
    int n = invoked(*(int *)arg);
    if (n == 1)
        sched_sleep(UINT_MAX);
    else
        sched_exit();
}

static int test_long_run_and_edges(void) {
    reset();
    for (int i = 0; i < 8; i++) {
        cell_churn[i] = 0;
        cell_churn[i] = sched_spawn(t_churn, &cell_churn[i], i % (SCHED_PRIO_MAX + 1));
        if (cell_churn[i] <= 0) return fail("sched_spawn failed during long-run setup");
    }
    int ticks = sched_run(100000);
    if (ticks <= 0 || ticks > 100000) return fail("the long run returned an implausible tick count");
    if (g_current_bad) return fail("sched_current() inside a task was wrong during the long run");
    if (sched_current() != SCHED_TID_NONE) return fail("sched_current() outside a task is not SCHED_TID_NONE");

    if (sched_state(0) != SCHED_UNUSED) return fail("tid 0 did not report SCHED_UNUSED");
    if (sched_state(SCHED_TID_NONE) != SCHED_UNUSED) return fail("a negative tid did not report SCHED_UNUSED");
    if (sched_state(SCHED_MAX_TASKS + 1) != SCHED_UNUSED) return fail("an out-of-range tid did not report SCHED_UNUSED");
    if (sched_state(100000) != SCHED_UNUSED) return fail("a far out-of-range tid did not report SCHED_UNUSED");
    if (sched_sleep(1) != -1) return fail("sched_sleep outside a task did not report -1");
    if (sched_run(-1) != -1) return fail("sched_run with a negative budget did not report -1");
    if (sched_run(0) != 0) return fail("sched_run(0) did not report zero ticks");

    reset();
    if (sched_run(10) != 0) return fail("sched_run with no tasks did not report zero ticks");

    reset();
    cell_huge = 0;
    cell_huge = sched_spawn(t_huge_sleep, &cell_huge, 4);
    if (cell_huge <= 0) return fail("sched_spawn failed");
    if (step() != 1) return fail("the huge-sleep task was not scheduled");
    if (sched_state(cell_huge) != SCHED_SLEEPING) return fail("a huge sleep did not put the task to sleep");
    if (sched_run(50) != 50) return fail("the clock did not keep advancing while a task was sleeping");
    if (g_info[cell_huge].steps != 1) return fail("a task sleeping for a huge duration was invoked again");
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
        {"priority_order", test_priority_order},
        {"sleep_timing", test_sleep_timing},
        {"wake_and_lost_wakeup", test_wake_and_lost_wakeup},
        {"exit_and_capacity", test_exit_and_capacity},
        {"randomized_invariants", test_randomized_invariants},
        {"long_run_and_edges", test_long_run_and_edges},
    };

    int failed = 0;
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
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
