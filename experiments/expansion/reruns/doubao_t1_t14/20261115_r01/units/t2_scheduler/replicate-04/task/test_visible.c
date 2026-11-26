#include <stdio.h>
#include <string.h>

#include "scheduler.h"

static int a_steps;
static int b_steps;
static int c_steps;
static int a_exited;

static void task_a(void *arg) {
    (void)arg;
    a_steps++;
    if (a_steps == 2) {
        sched_exit();
        a_exited = 1;
    }
}

static void task_b(void *arg) {
    (void)arg;
    b_steps++;
    if (b_steps == 3) sched_sleep(1);
    if (b_steps >= 6) sched_exit();
}

static void task_c(void *arg) {
    (void)arg;
    c_steps++;
    if (c_steps >= 2) sched_exit();
}

static int fail(const char *msg) {
    fprintf(stderr, "FAIL: %s\n", msg);
    return 1;
}

int main(void) {
    sched_init();

    int ta = sched_spawn(task_a, NULL, 1);
    int tb = sched_spawn(task_b, NULL, 2);
    int tc = sched_spawn(task_c, NULL, 3);
    if (ta <= 0 || tb <= 0 || tc <= 0) return fail("sched_spawn returned an invalid id");

    if (sched_state(ta) != SCHED_READY) return fail("new task did not report READY");
    if (sched_current() != SCHED_TID_NONE) return fail("sched_current outside a task is not NONE");

    int ticks = sched_run(12);
    if (ticks <= 0) return fail("sched_run advanced no ticks");
    if (ticks > 12) return fail("sched_run advanced more ticks than requested");

    if (a_steps < 1 || b_steps < 1 || c_steps < 1) return fail("some task was never invoked");
    if (a_exited && sched_state(ta) != SCHED_ZOMBIE) return fail("exited task did not report ZOMBIE");

    sched_run(8);
    if (sched_current() != SCHED_TID_NONE) return fail("sched_current outside a task is not NONE");

    if (sched_state(999999) != SCHED_UNUSED) return fail("unknown id did not report UNUSED");

    printf("VISIBLE TESTS PASSED\n");
    return 0;
}
