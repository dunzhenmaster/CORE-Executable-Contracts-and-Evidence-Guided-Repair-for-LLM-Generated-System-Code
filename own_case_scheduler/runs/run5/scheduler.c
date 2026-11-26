/*
 * scheduler.c -- small deterministic priority scheduler.
 *
 * See scheduler.h for the model. All bookkeeping lives in a fixed task table
 * plus a handful of file-scope statics; no allocator, threads or signals.
 */

#include "scheduler.h"

typedef struct {
    sched_task_fn fn;        /* entry point (may be NULL)                   */
    void         *arg;       /* opaque argument passed to fn               */
    int           state;     /* SCHED_UNUSED / READY / SLEEPING / ZOMBIE   */
    int           prio;      /* SCHED_PRIO_MIN .. SCHED_PRIO_MAX           */
    unsigned long long ready_seq; /* order in which it last became READY   */
    unsigned long long wake_tick; /* tick at which a SLEEPING task wakes   */
} sched_task;

static sched_task       g_tasks[SCHED_MAX_TASKS];
static unsigned long long g_tick;      /* current tick, 0 before the first   */
static unsigned long long g_seq;       /* monotonic "became READY" counter   */
static int              g_current;     /* tid being invoked, or NONE         */

/* Mark slot i READY, stamping it with the newest ready_seq. */
static void make_ready(int i) {
    g_tasks[i].state = SCHED_READY;
    g_tasks[i].ready_seq = ++g_seq;
}

void sched_init(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        g_tasks[i].fn = NULL;
        g_tasks[i].arg = NULL;
        g_tasks[i].state = SCHED_UNUSED;
        g_tasks[i].prio = SCHED_PRIO_MIN;
        g_tasks[i].ready_seq = 0;
        g_tasks[i].wake_tick = 0;
    }
    g_tick = 0;
    g_seq = 0;
    g_current = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    int i;

    if (priority < SCHED_PRIO_MIN) priority = SCHED_PRIO_MIN;
    if (priority > SCHED_PRIO_MAX) priority = SCHED_PRIO_MAX;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_UNUSED) {
            g_tasks[i].fn = fn;
            g_tasks[i].arg = arg;
            g_tasks[i].prio = priority;
            g_tasks[i].wake_tick = 0;
            make_ready(i);
            return i + 1; /* tids start at 1 */
        }
    }
    return SCHED_TID_NONE; /* table full */
}

int sched_state(int tid) {
    if (tid < 1 || tid > SCHED_MAX_TASKS) return SCHED_UNUSED;
    return g_tasks[tid - 1].state;
}

int sched_current(void) {
    return g_current;
}

int sched_sleep(unsigned ticks) {
    int i;

    if (g_current == SCHED_TID_NONE) return -1;

    i = g_current - 1;
    g_tasks[i].state = SCHED_SLEEPING;
    /* Suspended for the next `ticks` ticks: skipped on ticks
     * g_tick+1 .. g_tick+ticks, READY again on tick g_tick+ticks+1. */
    g_tasks[i].wake_tick = g_tick + (unsigned long long)ticks + 1ULL;
    return 0;
}

int sched_wake(int tid) {
    if (tid < 1 || tid > SCHED_MAX_TASKS) return 0;
    if (g_tasks[tid - 1].state != SCHED_SLEEPING) return 0;
    make_ready(tid - 1);
    return 1;
}

void sched_exit(void) {
    if (g_current == SCHED_TID_NONE) return;
    g_tasks[g_current - 1].state = SCHED_ZOMBIE;
}

/* Pick the READY task with the highest priority; ties go to the task that has
 * been READY the longest (smallest ready_seq), then to the lower tid. */
static int select_task(void) {
    int i, best = -1;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state != SCHED_READY) continue;
        if (best < 0) {
            best = i;
            continue;
        }
        if (g_tasks[i].prio > g_tasks[best].prio) {
            best = i;
        } else if (g_tasks[i].prio == g_tasks[best].prio) {
            if (g_tasks[i].ready_seq < g_tasks[best].ready_seq) {
                best = i;
            }
            /* equal ready_seq is impossible, but the lower index wins anyway
             * because we only replace on a strict "older" comparison. */
        }
    }
    return best;
}

int sched_run(int max_ticks) {
    int n;

    if (max_ticks < 0) return -1;

    for (n = 0; n < max_ticks; n++) {
        int i, pick;

        g_tick++;

        /* Wake sleeping tasks whose timer has expired. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (g_tasks[i].state == SCHED_SLEEPING &&
                g_tick >= g_tasks[i].wake_tick) {
                make_ready(i);
            }
        }

        pick = select_task();
        if (pick >= 0) {
            g_current = pick + 1;
            if (g_tasks[pick].fn) {
                g_tasks[pick].fn(g_tasks[pick].arg);
            }
            g_current = SCHED_TID_NONE;
        }
    }

    return n;
}
