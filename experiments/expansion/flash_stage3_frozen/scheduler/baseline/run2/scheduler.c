#include "scheduler.h"

/*
 * Deterministic priority scheduler.
 *
 * One tick == one clock step == at most one task step invocation. Selection
 * order: highest priority first, then the task that has been READY longest
 * (lowest ready sequence number), then the lowest task id.
 */

typedef struct {
    sched_task_fn fn;
    void *arg;
    int priority;
    int state;
    long long wake_tick;          /* tick at which a sleeping task becomes READY */
    unsigned long long ready_seq; /* stamp assigned when the task became READY   */
} sched_slot;

static sched_slot g_tasks[SCHED_MAX_TASKS];
static long long g_clock;          /* ticks elapsed since sched_init            */
static unsigned long long g_seq;   /* readiness stamp source                    */
static int g_current;              /* tid being invoked, or SCHED_TID_NONE      */

static int slot_ok(int tid) {
    return tid >= 1 && tid <= SCHED_MAX_TASKS;
}

static void mark_ready(int idx) {
    g_tasks[idx].state = SCHED_READY;
    g_tasks[idx].wake_tick = 0;
    g_tasks[idx].ready_seq = ++g_seq;
}

void sched_init(void) {
    for (int i = 0; i < SCHED_MAX_TASKS; i++) {
        g_tasks[i].fn = NULL;
        g_tasks[i].arg = NULL;
        g_tasks[i].priority = 0;
        g_tasks[i].state = SCHED_UNUSED;
        g_tasks[i].wake_tick = 0;
        g_tasks[i].ready_seq = 0;
    }
    g_clock = 0;
    g_seq = 0;
    g_current = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    if (fn == NULL) return SCHED_TID_NONE;

    int idx = -1;
    for (int i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_UNUSED) {
            idx = i;
            break;
        }
    }
    if (idx < 0) return SCHED_TID_NONE;

    if (priority < SCHED_PRIO_MIN) priority = SCHED_PRIO_MIN;
    if (priority > SCHED_PRIO_MAX) priority = SCHED_PRIO_MAX;

    g_tasks[idx].fn = fn;
    g_tasks[idx].arg = arg;
    g_tasks[idx].priority = priority;
    mark_ready(idx);
    return idx + 1;
}

int sched_state(int tid) {
    if (!slot_ok(tid)) return SCHED_UNUSED;
    return g_tasks[tid - 1].state;
}

int sched_current(void) {
    return g_current;
}

int sched_sleep(unsigned ticks) {
    if (g_current == SCHED_TID_NONE) return -1;

    int idx = g_current - 1;
    if (g_tasks[idx].state != SCHED_READY) return -1;

    g_tasks[idx].state = SCHED_SLEEPING;
    /* The next `ticks` ticks are skipped; READY again on tick
     * g_clock + ticks + 1. A zero-tick sleep just yields this tick. */
    g_tasks[idx].wake_tick = g_clock + (long long)ticks + 1;
    return 0;
}

int sched_wake(int tid) {
    if (!slot_ok(tid)) return 0;
    if (g_tasks[tid - 1].state != SCHED_SLEEPING) return 0;
    mark_ready(tid - 1);
    return 1;
}

void sched_exit(void) {
    if (g_current == SCHED_TID_NONE) return;
    int idx = g_current - 1;
    if (g_tasks[idx].state != SCHED_READY) return;
    g_tasks[idx].state = SCHED_ZOMBIE;
    g_tasks[idx].wake_tick = 0;
}

/* Pick the next READY task, or -1 when none is READY. */
static int pick_next(void) {
    int best = -1;
    for (int i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state != SCHED_READY) continue;
        if (best < 0) {
            best = i;
            continue;
        }
        if (g_tasks[i].priority > g_tasks[best].priority) {
            best = i;
        } else if (g_tasks[i].priority == g_tasks[best].priority) {
            if (g_tasks[i].ready_seq < g_tasks[best].ready_seq) {
                best = i;
            } else if (g_tasks[i].ready_seq == g_tasks[best].ready_seq &&
                       i < best) {
                best = i; /* defensive: stamps are unique */
            }
        }
    }
    return best;
}

int sched_run(int max_ticks) {
    if (max_ticks < 0) return -1;

    int done = 0;
    while (done < max_ticks) {
        /* Nothing can ever run again: no READY and no sleeping task. */
        int runnable = 0;
        for (int i = 0; i < SCHED_MAX_TASKS; i++) {
            if (g_tasks[i].state == SCHED_READY ||
                g_tasks[i].state == SCHED_SLEEPING) {
                runnable = 1;
                break;
            }
        }
        if (!runnable) break;

        g_clock++;

        /* Expire sleeps before selection so a task wakes on the right tick. */
        for (int i = 0; i < SCHED_MAX_TASKS; i++) {
            if (g_tasks[i].state == SCHED_SLEEPING &&
                g_clock >= g_tasks[i].wake_tick) {
                mark_ready(i);
            }
        }

        int idx = pick_next();
        if (idx >= 0) {
            g_current = idx + 1;
            g_tasks[idx].fn(g_tasks[idx].arg);
            g_current = SCHED_TID_NONE;
        }
        done++;
    }
    return done;
}
