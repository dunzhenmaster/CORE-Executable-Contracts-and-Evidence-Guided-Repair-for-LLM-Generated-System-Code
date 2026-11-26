#include "scheduler.h"

/*
 * Deterministic priority scheduler driven by explicit ticks.
 *
 * Bookkeeping lives entirely in the fixed task table and statics owned by
 * this module: no system allocator, no threads, no signals, no atomics.
 *
 * Selection rule (from scheduler.h): among READY tasks pick the highest
 * priority; among equal priorities the one READY the longest (FIFO, tracked
 * with ready_at); remaining ties broken by the lower task id.  A task that is
 * invoked and stays READY is re-armed at the back of its priority queue so
 * equal-priority tasks round-robin.
 */

struct task_slot {
    sched_task_fn fn;    /* task step function                */
    void *arg;           /* argument passed to fn             */
    int state;           /* SCHED_UNUSED/READY/SLEEPING/ZOMBIE */
    int priority;        /* SCHED_PRIO_MIN .. SCHED_PRIO_MAX   */
    int ready_at;        /* tick when it last became READY     */
    int sleep_left;      /* full ticks still to skip (SLEEPING) */
};

/* Slot index i holds task id i + 1. */
static struct task_slot tasks[SCHED_MAX_TASKS];
static int tick_count;                              /* last tick advanced, ticks are 1,2,3,... */
static int current_tid;                             /* task being invoked, or SCHED_TID_NONE  */

void sched_init(void) {
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        tasks[i].fn = NULL;
        tasks[i].arg = NULL;
        tasks[i].state = SCHED_UNUSED;
        tasks[i].priority = SCHED_PRIO_MIN;
        tasks[i].ready_at = 0;
        tasks[i].sleep_left = 0;
    }
    tick_count = 0;
    current_tid = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (tasks[i].state == SCHED_UNUSED)
            break;
    }
    if (i == SCHED_MAX_TASKS)
        return SCHED_TID_NONE;

    tasks[i].fn = fn;
    tasks[i].arg = arg;
    tasks[i].state = SCHED_READY;
    if (priority < SCHED_PRIO_MIN)
        tasks[i].priority = SCHED_PRIO_MIN;
    else if (priority > SCHED_PRIO_MAX)
        tasks[i].priority = SCHED_PRIO_MAX;
    else
        tasks[i].priority = priority;
    tasks[i].ready_at = tick_count;
    tasks[i].sleep_left = 0;

    return i + 1;
}

int sched_state(int tid) {
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return SCHED_UNUSED;
    return tasks[tid - 1].state;
}

int sched_current(void) {
    return current_tid;
}

int sched_sleep(unsigned ticks) {
    struct task_slot *t;

    if (current_tid == SCHED_TID_NONE)
        return -1;

    t = &tasks[current_tid - 1];
    if (ticks == 0) {
        /* No delay: stay READY, re-armed at the back of its queue. */
        t->state = SCHED_READY;
        t->ready_at = tick_count;
        t->sleep_left = 0;
    } else {
        t->state = SCHED_SLEEPING;
        t->sleep_left = (int)ticks;
    }
    return 0;
}

int sched_wake(int tid) {
    struct task_slot *t;

    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return 0;
    t = &tasks[tid - 1];
    if (t->state != SCHED_SLEEPING)
        return 0;

    t->state = SCHED_READY;
    t->ready_at = tick_count;
    t->sleep_left = 0;
    return 1;
}

void sched_exit(void) {
    if (current_tid == SCHED_TID_NONE)
        return;
    tasks[current_tid - 1].state = SCHED_ZOMBIE;
}

static int select_next(void) {
    int best = -1;
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (tasks[i].state != SCHED_READY)
            continue;
        if (best == -1 ||
            tasks[i].priority > tasks[best].priority ||
            (tasks[i].priority == tasks[best].priority &&
             (tasks[i].ready_at < tasks[best].ready_at ||
              (tasks[i].ready_at == tasks[best].ready_at &&
               i < best)))) {
            best = i;
        }
    }
    return best;
}

static int anything_left(void) {
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (tasks[i].state == SCHED_READY || tasks[i].state == SCHED_SLEEPING)
            return 1;
    }
    return 0;
}

int sched_run(int max_ticks) {
    int done;
    int i;

    if (max_ticks < 0)
        return -1;

    for (done = 0; done < max_ticks; done++) {
        int best;

        if (!anything_left())
            break;          /* nothing can ever run again: stop early */

        tick_count++;

        /* Expire sleeps.  A sleeping task skips exactly sleep_left ticks and
         * becomes READY at the start of the tick after the last one skipped. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (tasks[i].state == SCHED_SLEEPING) {
                if (tasks[i].sleep_left == 0) {
                    tasks[i].state = SCHED_READY;
                    tasks[i].ready_at = tick_count;
                } else {
                    tasks[i].sleep_left--;
                }
            }
        }

        best = select_next();
        if (best != -1) {
            current_tid = best + 1;
            if (tasks[best].fn != NULL)
                tasks[best].fn(tasks[best].arg);
            current_tid = SCHED_TID_NONE;

            /* If the step returned without sleeping/exiting, the task stays
             * READY and moves to the back of its priority queue. */
            if (tasks[best].state == SCHED_READY)
                tasks[best].ready_at = tick_count;
        }
    }

    return done;
}
