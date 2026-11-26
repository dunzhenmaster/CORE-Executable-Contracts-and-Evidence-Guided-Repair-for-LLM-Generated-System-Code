#include "scheduler.h"

/*
 * Small deterministic priority scheduler.
 *
 * Model (from scheduler.h):
 *  - The caller drives the system with sched_run(): one tick advances the
 *    clock by one, and during a tick exactly one READY task's function is
 *    invoked once (if any task is READY).
 *  - A task function that simply returns stays READY and may be selected
 *    again; sched_sleep() pauses it; sched_exit() terminates it.
 *  - Higher priority values are more important. Among READY tasks of equal
 *    priority, the one that has been READY the longest is selected first,
 *    and remaining ties are broken by the lower task id.
 *  - Ticks are numbered 1, 2, 3, ...
 */

enum task_state {
    TS_UNUSED = SCHED_UNUSED,
    TS_READY = SCHED_READY,
    TS_SLEEPING = SCHED_SLEEPING,
    TS_ZOMBIE = SCHED_ZOMBIE
};

struct task {
    sched_task_fn fn;
    void *arg;
    int priority;    /* SCHED_PRIO_MIN .. SCHED_PRIO_MAX */
    int state;       /* enum task_state */
    long long ready_at;  /* tick at which the task last became READY; used
                          * as the "READY the longest" FIFO key. Sleeping
                          * tasks update it when they wake. */
    long long wake_tick; /* first tick on which a sleeping task may run. */
};

/* All bookkeeping lives in this fixed table and in statics owned by the
 * scheduler; no allocator, no threads. */
static struct task tasks[SCHED_MAX_TASKS];
static int task_count;          /* number of slots ever handed out */
static int cur_tid;             /* task being invoked, or SCHED_TID_NONE */
static long long clock_tick;    /* ticks completed so far */

void sched_init(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        tasks[i].fn = 0;
        tasks[i].arg = 0;
        tasks[i].priority = SCHED_PRIO_MIN;
        tasks[i].state = TS_UNUSED;
        tasks[i].ready_at = 0;
        tasks[i].wake_tick = 0;
    }
    task_count = 0;
    cur_tid = SCHED_TID_NONE;
    clock_tick = 0;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    if (task_count >= SCHED_MAX_TASKS) return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX) {
        return SCHED_TID_NONE;
    }
    struct task *t = &tasks[task_count];
    t->fn = fn;
    t->arg = arg;
    t->priority = priority;
    t->state = TS_READY;
    t->ready_at = clock_tick + 1;   /* becomes READY for the coming tick */
    t->wake_tick = 0;
    task_count++;
    return task_count;              /* ids are 1, 2, 3, ... */
}

int sched_state(int tid) {
    if (tid < 1 || tid > task_count) return SCHED_UNUSED;
    return tasks[tid - 1].state;
}

int sched_current(void) {
    return cur_tid;
}

int sched_sleep(unsigned ticks) {
    if (cur_tid == SCHED_TID_NONE) return -1;
    struct task *t = &tasks[cur_tid - 1];
    t->state = TS_SLEEPING;
    /* Sleeping through the next `ticks` ticks: the task becomes READY again
     * on tick clock_tick + ticks + 1 (the current tick is spent already). */
    t->wake_tick = clock_tick + (long long)ticks + 1;
    t->ready_at = t->wake_tick;
    return 0;
}

int sched_wake(int tid) {
    if (tid < 1 || tid > task_count) return 0;
    struct task *t = &tasks[tid - 1];
    if (t->state != TS_SLEEPING) return 0;
    t->state = TS_READY;
    /* A task woken early competes from now on. */
    t->ready_at = clock_tick + 1;
    t->wake_tick = 0;
    return 1;
}

void sched_exit(void) {
    if (cur_tid == SCHED_TID_NONE) return;
    tasks[cur_tid - 1].state = TS_ZOMBIE;
}

/* Pick the READY task with the highest priority; among equal priorities the
 * one READY the longest (smallest ready_at); remaining ties by lower id. */
static int pick_next(void) {
    int best = -1;
    int i;
    for (i = 0; i < task_count; i++) {
        struct task *t = &tasks[i];
        if (t->state != TS_READY) continue;
        if (best < 0) {
            best = i;
            continue;
        }
        struct task *b = &tasks[best];
        if (t->priority > b->priority) {
            best = i;
        } else if (t->priority == b->priority) {
            if (t->ready_at < b->ready_at) {
                best = i;
            } else if (t->ready_at == b->ready_at && i < best) {
                /* i iterates upward, so i < best never triggers here;
                 * kept explicit to document the lower-id tiebreak. */
                best = i;
            }
        }
    }
    return best;
}

int sched_run(int max_ticks) {
    if (max_ticks < 0) return -1;

    int advanced = 0;
    while (advanced < max_ticks) {
        /* Wake sleeping tasks whose sleep has expired: a task becomes READY
         * when its sleep expires, which happens at the start of the tick it
         * is scheduled to wake on. */
        int i;
        for (i = 0; i < task_count; i++) {
            struct task *t = &tasks[i];
            if (t->state == TS_SLEEPING && clock_tick + 1 >= t->wake_tick) {
                t->state = TS_READY;
                t->wake_tick = 0;
            }
        }

        int idx = pick_next();
        if (idx < 0) break;  /* nothing READY: stop early, no idle ticks */

        cur_tid = idx + 1;
        struct task *t = &tasks[idx];
        t->ready_at = clock_tick + 1;  /* it is READY now, running on this
                                        * tick; if it returns it has been
                                        * READY for exactly one tick and
                                        * round-robins among equals. */
        sched_task_fn fn = t->fn;
        fn(t->arg);
        cur_tid = SCHED_TID_NONE;

        clock_tick++;
        advanced++;
    }

    return advanced;
}
