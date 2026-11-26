/*
 * Deterministic priority scheduler for scheduler.h.
 *
 * Design
 * ------
 * A single fixed table of SCHED_MAX_TASKS task slots. A task id is
 * (slot index + 1); a slot is reusable once its task has exited (ZOMBIE) and
 * later spawns take the lowest-numbered free slot.
 *
 * The caller drives the clock through sched_run(). Each tick increments the
 * clock and, if any task is READY, invokes exactly one READY task once.
 *
 * Selection: highest priority wins; among equal priority the task that has
 * been READY the longest (smallest "ready stamp", i.e. the clock value at the
 * moment it entered the READY state) wins; remaining ties are broken by the
 * lower task id. A task that is selected and simply returns never left the
 * READY state, so it keeps its ready stamp.
 */

#include "scheduler.h"

typedef struct {
    sched_task_fn fn;
    void *arg;
    int priority;
    int state;                      /* SCHED_UNUSED / READY / SLEEPING / ZOMBIE */
    unsigned long long ready_stamp; /* clock when the task last entered READY */
    unsigned long long wake_tick;   /* first tick the task is eligible (SLEEPING) */
} task_slot;

static task_slot g_tasks[SCHED_MAX_TASKS];
static unsigned long long g_clock;   /* number of ticks advanced so far */
static int g_current;                /* tid being invoked, or SCHED_TID_NONE */

#define ULL_MAX  ((unsigned long long)-1)

void sched_init(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        g_tasks[i].fn = NULL;
        g_tasks[i].arg = NULL;
        g_tasks[i].priority = 0;
        g_tasks[i].state = SCHED_UNUSED;
        g_tasks[i].ready_stamp = 0;
        g_tasks[i].wake_tick = 0;
    }
    g_clock = 0;
    g_current = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    int i;

    if (fn == NULL) return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX)
        return SCHED_TID_NONE;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_UNUSED || g_tasks[i].state == SCHED_ZOMBIE) {
            g_tasks[i].fn = fn;
            g_tasks[i].arg = arg;
            g_tasks[i].priority = priority;
            g_tasks[i].state = SCHED_READY;
            g_tasks[i].ready_stamp = g_clock;
            g_tasks[i].wake_tick = 0;
            return i + 1;
        }
    }
    return SCHED_TID_NONE;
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
    unsigned long long add;

    if (g_current == SCHED_TID_NONE) return -1;
    i = g_current - 1;

    if (ticks == 0) {
        /* Skips no tick: the task stays READY and is eligible next tick. */
        if (g_tasks[i].state == SCHED_SLEEPING)
            g_tasks[i].state = SCHED_READY;
        return 0;
    }

    /* Not invoked during ticks k+1 .. k+ticks, eligible from k+ticks+1. */
    g_tasks[i].state = SCHED_SLEEPING;
    add = (unsigned long long)ticks + 1ULL;
    if (g_clock > ULL_MAX - add)
        g_tasks[i].wake_tick = ULL_MAX;   /* saturate: never wraps to "ready now" */
    else
        g_tasks[i].wake_tick = g_clock + add;
    return 0;
}

int sched_wake(int tid) {
    int i;

    if (tid < 1 || tid > SCHED_MAX_TASKS) return 0;
    i = tid - 1;
    if (g_tasks[i].state != SCHED_SLEEPING) return 0;

    g_tasks[i].state = SCHED_READY;
    g_tasks[i].ready_stamp = g_clock;
    return 1;
}

void sched_exit(void) {
    if (g_current == SCHED_TID_NONE) return;
    g_tasks[g_current - 1].state = SCHED_ZOMBIE;
}

int sched_run(int max_ticks) {
    int count = 0;

    if (max_ticks < 0) return -1;

    while (count < max_ticks) {
        int i, best = -1;

        /* Stop early when the clock could never make anything runnable again. */
        {
            int runnable = 0;
            for (i = 0; i < SCHED_MAX_TASKS; i++) {
                if (g_tasks[i].state == SCHED_READY ||
                    g_tasks[i].state == SCHED_SLEEPING) {
                    runnable = 1;
                    break;
                }
            }
            if (!runnable) break;
        }

        g_clock++;

        /* Wake any sleep whose expiry has arrived (eligible from this tick). */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (g_tasks[i].state == SCHED_SLEEPING &&
                g_tasks[i].wake_tick <= g_clock) {
                g_tasks[i].state = SCHED_READY;
                g_tasks[i].ready_stamp = g_clock;
            }
        }

        /* Select: highest priority, then longest READY, then lowest tid. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (g_tasks[i].state != SCHED_READY) continue;
            if (best < 0) { best = i; continue; }
            if (g_tasks[i].priority > g_tasks[best].priority) {
                best = i;
            } else if (g_tasks[i].priority == g_tasks[best].priority) {
                if (g_tasks[i].ready_stamp < g_tasks[best].ready_stamp) {
                    best = i;
                } else if (g_tasks[i].ready_stamp == g_tasks[best].ready_stamp &&
                           i < best) {
                    best = i;
                }
            }
        }

        if (best >= 0) {
            sched_task_fn fn = g_tasks[best].fn;
            void *arg = g_tasks[best].arg;
            g_current = best + 1;
            fn(arg);
            g_current = SCHED_TID_NONE;
        }

        count++;
    }

    return count;
}
