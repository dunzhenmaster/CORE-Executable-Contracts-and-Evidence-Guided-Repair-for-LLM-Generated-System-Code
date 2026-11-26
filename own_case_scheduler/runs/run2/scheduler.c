/*
 * scheduler.c - small deterministic priority scheduler.
 *
 * Model (see scheduler.h):
 *   - A fixed table of SCHED_MAX_TASKS task slots. Task ids are slot index + 1.
 *   - The caller drives the system with sched_run(); each tick advances the
 *     clock by one and, if any task is READY, invokes exactly one of them once.
 *   - Higher priority wins. Equal priority is resolved by "READY the longest"
 *     and finally by the lower task id.
 *
 * No allocation, no threads, no signals: all state lives in this file's statics.
 */

#include "scheduler.h"

typedef struct {
    sched_task_fn fn;          /* entry point, NULL when the slot is unused   */
    void         *arg;         /* argument passed to fn                       */
    int           state;       /* SCHED_UNUSED / READY / SLEEPING / ZOMBIE    */
    int           priority;    /* SCHED_PRIO_MIN .. SCHED_PRIO_MAX            */
    long long     wake_tick;   /* SLEEPING: clock value at/after which READY  */
    long long     seq;         /* ready ordering; smaller == ready longer     */
} sched_task;

static sched_task tasks[SCHED_MAX_TASKS];

/* Number of ticks executed so far; ticks are numbered 1, 2, 3, ... */
static long long clock_ticks;

/* Monotonic stamp handed out whenever a task enters the READY state.  Among
 * tasks of equal priority the smallest stamp (the longest-ready task) wins. */
static long long ready_seq;

/* Task currently being invoked, or SCHED_TID_NONE outside a task. */
static int current_tid;

void sched_init(void) {
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        tasks[i].fn        = 0;
        tasks[i].arg       = 0;
        tasks[i].state     = SCHED_UNUSED;
        tasks[i].priority  = SCHED_PRIO_MIN;
        tasks[i].wake_tick = 0;
        tasks[i].seq       = 0;
    }
    clock_ticks = 0;
    ready_seq   = 0;
    current_tid = SCHED_TID_NONE;
}

static int clamp_priority(int p) {
    if (p < SCHED_PRIO_MIN) return SCHED_PRIO_MIN;
    if (p > SCHED_PRIO_MAX) return SCHED_PRIO_MAX;
    return p;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    int i;

    if (fn == 0) return SCHED_TID_NONE;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (tasks[i].state == SCHED_UNUSED) {
            tasks[i].fn        = fn;
            tasks[i].arg       = arg;
            tasks[i].priority  = clamp_priority(priority);
            tasks[i].wake_tick = 0;
            tasks[i].state     = SCHED_READY;
            tasks[i].seq       = ++ready_seq;
            return i + 1;
        }
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid) {
    if (tid < 1 || tid > SCHED_MAX_TASKS) return SCHED_UNUSED;
    return tasks[tid - 1].state;
}

int sched_current(void) {
    return current_tid;
}

int sched_sleep(unsigned ticks) {
    sched_task *t;

    if (current_tid == SCHED_TID_NONE) return -1;

    t = &tasks[current_tid - 1];
    /* Suspended for the next `ticks` ticks: it is not selectable on any of
     * them and becomes READY again on the tick after them. */
    t->wake_tick = clock_ticks + (long long)ticks + 1;
    t->state     = SCHED_SLEEPING;
    return 0;
}

int sched_wake(int tid) {
    sched_task *t;

    if (tid < 1 || tid > SCHED_MAX_TASKS) return 0;

    t = &tasks[tid - 1];
    if (t->state != SCHED_SLEEPING) return 0;

    t->state     = SCHED_READY;
    t->wake_tick = 0;
    t->seq       = ++ready_seq;
    return 1;
}

void sched_exit(void) {
    if (current_tid == SCHED_TID_NONE) return;
    tasks[current_tid - 1].state = SCHED_ZOMBIE;
}

/* Move every SLEEPING task whose sleep has expired into the READY state. */
static void wake_expired(void) {
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (tasks[i].state == SCHED_SLEEPING && tasks[i].wake_tick <= clock_ticks) {
            tasks[i].state = SCHED_READY;
            tasks[i].seq   = ++ready_seq;
        }
    }
}

/* Best READY task: highest priority, then longest ready, then lowest id. */
static int select_task(void) {
    int best = -1;
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (tasks[i].state != SCHED_READY) continue;

        if (best < 0) {
            best = i;
        } else if (tasks[i].priority > tasks[best].priority) {
            best = i;
        } else if (tasks[i].priority == tasks[best].priority &&
                   tasks[i].seq < tasks[best].seq) {
            best = i;
        }
        /* equal priority and equal seq: keep the lower id (already in `best`) */
    }
    return best;
}

static int has_ready(void) {
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (tasks[i].state == SCHED_READY) return 1;
    }
    return 0;
}

/* Smallest wake_tick among SLEEPING tasks, or 0 if there are none. */
static long long earliest_wake(void) {
    long long best = 0;
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (tasks[i].state != SCHED_SLEEPING) continue;
        if (best == 0 || tasks[i].wake_tick < best) best = tasks[i].wake_tick;
    }
    return best;
}

/* Any task that could still run: READY now, or SLEEPING and thus READY later. */
static int any_work_left(void) {
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (tasks[i].state == SCHED_READY || tasks[i].state == SCHED_SLEEPING) return 1;
    }
    return 0;
}

int sched_run(int max_ticks) {
    int done = 0;

    if (max_ticks < 0) return -1;

    while (done < max_ticks) {
        /* Nothing can ever run again (empty table, or only zombies): stop. */
        if (!any_work_left()) break;

        /* Idle ticks with only sleeping tasks: skip straight to just before the
         * earliest wake-up instead of spinning one tick at a time. */
        if (!has_ready()) {
            long long wake   = earliest_wake();          /* > clock_ticks */
            long long need   = wake - clock_ticks;       /* ticks to reach it */
            long long budget = (long long)max_ticks - done;

            if (need - 1 >= budget) {
                /* The wake-up is out of reach within this call: just run out
                 * the remaining ticks with nothing to invoke. */
                clock_ticks += budget;
                done        += (int)budget;
                break;
            }
            clock_ticks += need - 1;
            done        += (int)(need - 1);
            /* Fall through: the following tick is the one the sleeper wakes on. */
        }

        clock_ticks++;
        done++;
        wake_expired();

        {
            int idx = select_task();
            if (idx >= 0) {
                sched_task *t = &tasks[idx];

                /* It stays READY unless it sleeps/exits, so give it a fresh
                 * stamp and send it to the back of its priority's queue. */
                t->seq = ++ready_seq;

                current_tid = idx + 1;
                t->fn(t->arg);
                current_tid = SCHED_TID_NONE;
            }
        }
    }

    return done;
}
