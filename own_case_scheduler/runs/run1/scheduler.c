/*
 * scheduler.c -- small deterministic priority scheduler.
 *
 * All bookkeeping lives in a fixed task table plus a few statics owned by the
 * scheduler; no dynamic allocation, threads or signals are used.
 *
 * Model
 * -----
 * The caller drives the system with sched_run(max_ticks).  A tick advances the
 * clock by one and, if any task is READY, invokes exactly one of them once.
 * Ticks are numbered 1, 2, 3, ...
 *
 * Selection among READY tasks:
 *   1. highest priority first (larger value wins),
 *   2. then the task that has been READY the longest (smallest ready stamp),
 *   3. then the lower task id.
 * A task that is dispatched and simply returns stays READY but is stamped with
 * the current tick, so it moves to the back of its priority's queue and equal
 * priority tasks rotate fairly.
 */

#include "scheduler.h"

typedef struct {
    sched_task_fn      fn;
    void              *arg;
    int                state;      /* one of SCHED_UNUSED/READY/SLEEPING/ZOMBIE */
    int                prio;       /* clamped to [SCHED_PRIO_MIN, SCHED_PRIO_MAX] */
    unsigned long long ready_at;   /* tick at which the task last became READY   */
    unsigned long long wake_at;    /* tick at which a sleeper becomes READY      */
} task_t;

static task_t             g_tasks[SCHED_MAX_TASKS];
static unsigned long long g_clock;    /* current tick number (0 before tick 1) */
static int                g_current;  /* task being invoked, or SCHED_TID_NONE */

/* Return the slot index for a valid tid, or -1. */
static int slot_of(int tid) {
    if (tid < 1 || tid > SCHED_MAX_TASKS) return -1;
    return tid - 1;
}

/* True if any task can still make progress (READY or SLEEPING). */
static int any_live(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_READY ||
            g_tasks[i].state == SCHED_SLEEPING) {
            return 1;
        }
    }
    return 0;
}

/* Select the READY task to run this tick, or SCHED_TID_NONE. */
static int select_ready(void) {
    int i, best = -1;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state != SCHED_READY) continue;
        if (best < 0) { best = i; continue; }

        if (g_tasks[i].prio > g_tasks[best].prio) {
            best = i;
        } else if (g_tasks[i].prio == g_tasks[best].prio) {
            if (g_tasks[i].ready_at < g_tasks[best].ready_at) {
                best = i;
            } else if (g_tasks[i].ready_at == g_tasks[best].ready_at) {
                /* strictly increasing scan: lower index (lower tid) already won */
                if (i < best) best = i;
            }
        }
    }
    return (best < 0) ? SCHED_TID_NONE : best + 1;
}

void sched_init(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        g_tasks[i].fn = 0;
        g_tasks[i].arg = 0;
        g_tasks[i].state = SCHED_UNUSED;
        g_tasks[i].prio = 0;
        g_tasks[i].ready_at = 0;
        g_tasks[i].wake_at = 0;
    }
    g_clock = 0;
    g_current = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    int i;
    if (fn == 0) return SCHED_TID_NONE;

    if (priority < SCHED_PRIO_MIN) priority = SCHED_PRIO_MIN;
    if (priority > SCHED_PRIO_MAX) priority = SCHED_PRIO_MAX;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_UNUSED) {
            g_tasks[i].fn = fn;
            g_tasks[i].arg = arg;
            g_tasks[i].prio = priority;
            g_tasks[i].state = SCHED_READY;
            g_tasks[i].ready_at = g_clock;
            g_tasks[i].wake_at = 0;
            return i + 1;
        }
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid) {
    int s = slot_of(tid);
    if (s < 0) return SCHED_UNUSED;
    return g_tasks[s].state;
}

int sched_current(void) {
    return g_current;
}

int sched_sleep(unsigned ticks) {
    int s;
    if (g_current == SCHED_TID_NONE) return -1;
    s = g_current - 1;
    g_tasks[s].state = SCHED_SLEEPING;
    /* Suspended for the next `ticks` ticks: eligible again at tick T+ticks+1. */
    g_tasks[s].wake_at = g_clock + (unsigned long long)ticks + 1ULL;
    return 0;
}

int sched_wake(int tid) {
    int s = slot_of(tid);
    if (s < 0) return 0;
    if (g_tasks[s].state != SCHED_SLEEPING) return 0;
    g_tasks[s].state = SCHED_READY;
    g_tasks[s].ready_at = g_clock;
    return 1;
}

void sched_exit(void) {
    int s;
    if (g_current == SCHED_TID_NONE) return;
    s = g_current - 1;
    g_tasks[s].state = SCHED_ZOMBIE;
}

int sched_run(int max_ticks) {
    int done = 0;
    if (max_ticks < 0) return -1;

    while (done < max_ticks) {
        int i, t;

        if (!any_live()) break;      /* nothing can ever run again */

        g_clock++;                   /* this tick's number */

        /* Wake sleepers whose deadline has arrived. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (g_tasks[i].state == SCHED_SLEEPING &&
                g_tasks[i].wake_at <= g_clock) {
                g_tasks[i].state = SCHED_READY;
                g_tasks[i].ready_at = g_clock;
            }
        }

        t = select_ready();
        if (t != SCHED_TID_NONE) {
            int s = t - 1;
            g_current = t;
            g_tasks[s].fn(g_tasks[s].arg);
            g_current = SCHED_TID_NONE;
            /* Ran a step but did not sleep/exit: back of its queue. */
            if (g_tasks[s].state == SCHED_READY) {
                g_tasks[s].ready_at = g_clock;
            }
        }

        done++;
    }
    return done;
}
