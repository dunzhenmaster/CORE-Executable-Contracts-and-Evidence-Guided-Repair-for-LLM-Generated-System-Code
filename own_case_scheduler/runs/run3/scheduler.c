#include "scheduler.h"

/*
 * Deterministic priority scheduler.
 *
 * Model (from scheduler.h):
 *   - The clock starts at 0 and ticks are numbered 1, 2, 3, ...
 *   - sched_run(max_ticks) advances the clock by at most max_ticks ticks.
 *     Each tick invokes exactly one READY task (if any READY task exists).
 *   - A task step that simply returns stays READY; sched_sleep() pauses it,
 *     sched_exit() finishes it.
 *   - Selection: highest priority first; among equal priority the task that
 *     has been READY the longest; remaining ties by lower task id.
 *
 * All bookkeeping lives in the fixed table below and in file-scope statics;
 * there is no dynamic allocation, no threading and no signal use.
 */

typedef struct {
    sched_task_fn fn;          /* entry point                    */
    void         *arg;         /* user argument                  */
    int           priority;    /* 0..7, higher is more important */
    int           state;       /* SCHED_UNUSED / READY / SLEEPING / ZOMBIE */
    unsigned long ready_seq;   /* order in which the task became READY    */
    long          wake_tick;   /* tick at which a sleeping task revives   */
} sched_task_t;

/* Slot i is task id (i + 1); ids are 1..SCHED_MAX_TASKS. */
static sched_task_t   g_tasks[SCHED_MAX_TASKS];
static long           g_clock;      /* ticks elapsed so far (0 before first tick) */
static int            g_current;    /* running tid, or SCHED_TID_NONE             */
static unsigned long  g_ready_seq;  /* monotonically increasing READY ticket      */
static int            g_inited;

/* Convert a task id to a table slot, or -1 if the id is unknown/unused. */
static int slot_of(int tid) {
    if (tid < 1 || tid > SCHED_MAX_TASKS) return -1;
    return tid - 1;
}

/* Mark a task READY and stamp it with a fresh ordering ticket, so that it is
 * considered "least recently READY" relative to anything already waiting. */
static void make_ready(int slot) {
    g_tasks[slot].state = SCHED_READY;
    g_tasks[slot].ready_seq = g_ready_seq++;
}

/* Pick the slot of the task to run, or -1 if none is READY. */
static int pick_ready(void) {
    int best = -1;
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state != SCHED_READY) continue;
        if (best == -1) { best = i; continue; }
        if (g_tasks[i].priority > g_tasks[best].priority) {
            best = i;
        } else if (g_tasks[i].priority == g_tasks[best].priority) {
            if (g_tasks[i].ready_seq < g_tasks[best].ready_seq) {
                best = i;
            } else if (g_tasks[i].ready_seq == g_tasks[best].ready_seq &&
                       i < best) {
                /* Equal tickets can only occur at identical ready times;
                 * lower task id wins. */
                best = i;
            }
        }
    }
    return best;
}

/* True if at least one task could still be selected either now or after a
 * future tick (i.e. it is READY, or SLEEPING and thus will revive). */
static int any_runnable(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_READY ||
            g_tasks[i].state == SCHED_SLEEPING) {
            return 1;
        }
    }
    return 0;
}

void sched_init(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        g_tasks[i].fn = 0;
        g_tasks[i].arg = 0;
        g_tasks[i].priority = 0;
        g_tasks[i].state = SCHED_UNUSED;
        g_tasks[i].ready_seq = 0;
        g_tasks[i].wake_tick = 0;
    }
    g_clock = 0;
    g_current = SCHED_TID_NONE;
    g_ready_seq = 0;
    g_inited = 1;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    int i;
    if (fn == 0) return SCHED_TID_NONE;
    if (!g_inited) sched_init();

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_UNUSED) {
            g_tasks[i].fn = fn;
            g_tasks[i].arg = arg;
            if (priority < SCHED_PRIO_MIN) priority = SCHED_PRIO_MIN;
            if (priority > SCHED_PRIO_MAX) priority = SCHED_PRIO_MAX;
            g_tasks[i].priority = priority;
            g_tasks[i].wake_tick = 0;
            make_ready(i);
            return i + 1;
        }
    }
    return SCHED_TID_NONE; /* table full */
}

int sched_state(int tid) {
    int slot = slot_of(tid);
    if (slot < 0) return SCHED_UNUSED;
    if (g_tasks[slot].state == SCHED_UNUSED) return SCHED_UNUSED;
    return g_tasks[slot].state;
}

int sched_current(void) {
    return g_current;
}

int sched_sleep(unsigned ticks) {
    int slot;
    if (g_current == SCHED_TID_NONE) return -1;
    slot = g_current - 1;
    g_tasks[slot].state = SCHED_SLEEPING;
    /* Suspend for the next `ticks` ticks: not eligible for ticks
     * g_clock+1 .. g_clock+ticks, eligible again at g_clock+ticks+1. */
    g_tasks[slot].wake_tick = g_clock + (long)ticks + 1;
    return 0;
}

int sched_wake(int tid) {
    int slot = slot_of(tid);
    if (slot < 0) return 0;
    if (g_tasks[slot].state != SCHED_SLEEPING) return 0;
    make_ready(slot);
    return 1;
}

void sched_exit(void) {
    if (g_current == SCHED_TID_NONE) return;
    g_tasks[g_current - 1].state = SCHED_ZOMBIE;
}

int sched_run(int max_ticks) {
    int advanced = 0;
    int i;

    if (max_ticks < 0) return -1;
    if (!g_inited) sched_init();

    while (advanced < max_ticks) {
        int slot;
        if (!any_runnable()) break; /* nothing left to do */

        /* Advance the clock by one tick. */
        g_clock++;
        advanced++;

        /* Revive any tasks whose sleep has expired by this tick. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (g_tasks[i].state == SCHED_SLEEPING &&
                g_clock >= g_tasks[i].wake_tick) {
                make_ready(i);
            }
        }

        /* Invoke exactly one READY task, if there is one. */
        slot = pick_ready();
        if (slot >= 0) {
            g_current = slot + 1;
            g_tasks[slot].fn(g_tasks[slot].arg);
            g_current = SCHED_TID_NONE;
            /* If the step returned without sleeping or exiting the task stays
             * READY, but it moves to the back of the equal-priority order. */
            if (g_tasks[slot].state == SCHED_READY) {
                g_tasks[slot].ready_seq = g_ready_seq++;
            }
        }
    }
    return advanced;
}
