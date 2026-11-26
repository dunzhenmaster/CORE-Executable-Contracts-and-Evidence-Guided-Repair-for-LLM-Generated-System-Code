#include "scheduler.h"

/*
 * Fixed-table, tick-driven priority scheduler.
 *
 * All state lives in a static table of SCHED_MAX_TASKS slots plus a few
 * static scalars.  A task id is (slot index + 1), so tids run from 1 to
 * SCHED_MAX_TASKS and a slot's state doubles as its occupancy marker
 * (SCHED_UNUSED == 0).  Zombie slots are never recycled: a tid keeps its
 * identity for the lifetime of the scheduler.
 */

struct sched_task {
    sched_task_fn fn;        /* entry function                       */
    void *arg;               /* opaque argument passed to fn         */
    int state;               /* SCHED_UNUSED/READY/SLEEPING/ZOMBIE   */
    int priority;            /* clipped to [SCHED_PRIO_MIN, _MAX]    */
    long long ready_since;   /* tick at which it last became READY   */
    long long wake_tick;     /* first tick on which sleep expires    */
};

static struct sched_task g_table[SCHED_MAX_TASKS];
static long long g_clock;              /* number of ticks executed  */
static int g_current;                  /* tid being dispatched      */

void sched_init(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        g_table[i].fn = 0;
        g_table[i].arg = 0;
        g_table[i].state = SCHED_UNUSED;
        g_table[i].priority = 0;
        g_table[i].ready_since = 0;
        g_table[i].wake_tick = 0;
    }
    g_clock = 0;
    g_current = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    int i;

    if (fn == 0)
        return SCHED_TID_NONE;

    if (priority < SCHED_PRIO_MIN)
        priority = SCHED_PRIO_MIN;
    else if (priority > SCHED_PRIO_MAX)
        priority = SCHED_PRIO_MAX;

    /* Lowest free slot first, which also yields the lowest free tid. */
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_table[i].state == SCHED_UNUSED) {
            g_table[i].fn = fn;
            g_table[i].arg = arg;
            g_table[i].state = SCHED_READY;
            g_table[i].priority = priority;
            g_table[i].ready_since = g_clock;
            g_table[i].wake_tick = 0;
            return i + 1;
        }
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return SCHED_UNUSED;
    return g_table[tid - 1].state;
}

int sched_current(void)
{
    return g_current;
}

int sched_sleep(unsigned ticks)
{
    struct sched_task *t;

    if (g_current == SCHED_TID_NONE)
        return -1;

    t = &g_table[g_current - 1];
    t->state = SCHED_SLEEPING;
    /*
     * Called during tick g_clock == T.  The task must be suspended for the
     * next `ticks` ticks (T+1 .. T+ticks) and become READY again on tick
     * T+ticks+1, which is the first tick whose number reaches wake_tick.
     */
    t->wake_tick = g_clock + (long long)ticks + 1;
    return 0;
}

int sched_wake(int tid)
{
    struct sched_task *t;

    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return 0;

    t = &g_table[tid - 1];
    if (t->state != SCHED_SLEEPING)
        return 0;

    t->state = SCHED_READY;
    t->ready_since = g_clock;
    t->wake_tick = 0;
    return 1;
}

void sched_exit(void)
{
    struct sched_task *t;

    if (g_current == SCHED_TID_NONE)
        return;

    t = &g_table[g_current - 1];
    t->state = SCHED_ZOMBIE;
    t->wake_tick = 0;
}

int sched_run(int max_ticks)
{
    int tick;

    if (max_ticks < 0)
        return -1;

    for (tick = 0; tick < max_ticks; tick++) {
        int i;
        int best;

        g_clock++;

        /* Expire sleeps: anything due on this tick is READY before pick. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            struct sched_task *t = &g_table[i];
            if (t->state == SCHED_SLEEPING && t->wake_tick <= g_clock) {
                t->state = SCHED_READY;
                t->ready_since = g_clock;
                t->wake_tick = 0;
            }
        }

        /*
         * Pick the READY task with the highest priority; ties go to the
         * one that has been READY the longest, then to the lower tid.
         */
        best = SCHED_TID_NONE;
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            struct sched_task *t = &g_table[i];
            struct sched_task *b;

            if (t->state != SCHED_READY)
                continue;
            if (best == SCHED_TID_NONE) {
                best = i;
                continue;
            }
            b = &g_table[best];
            if (t->priority > b->priority ||
                (t->priority == b->priority &&
                 (t->ready_since < b->ready_since ||
                  (t->ready_since == b->ready_since && i < best)))) {
                best = i;
            }
        }

        if (best != SCHED_TID_NONE) {
            struct sched_task *t = &g_table[best];

            g_current = best + 1;
            t->fn(t->arg);
            g_current = SCHED_TID_NONE;

            /*
             * If the step simply returned, the task is still READY:
             * refresh its READY timestamp so it goes behind peers that
             * have waited longer (deterministic round-robin per level).
             * sched_sleep()/sched_exit() changed the state already.
             */
            if (t->state == SCHED_READY)
                t->ready_since = g_clock;
        }
    }

    return max_ticks;
}
