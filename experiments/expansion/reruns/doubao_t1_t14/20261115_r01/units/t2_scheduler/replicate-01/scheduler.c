#include "scheduler.h"

/*
 * Fixed-table, tick-driven deterministic priority scheduler.
 *
 * All state lives in the static task table plus two statics (the tick clock
 * and the id of the task currently running). No allocation, threads, signals
 * or I/O are used.
 */

struct sched_task {
    sched_task_fn fn;
    void         *arg;
    int           priority;
    int           state;        /* SCHED_UNUSED / READY / SLEEPING / ZOMBIE */
    int           ready_since;  /* clock tick at which the task last became READY */
    int           wake_at;      /* clock tick after which a SLEEPING task wakes */
};

static struct sched_task g_table[SCHED_MAX_TASKS];
static int               g_clock;   /* number of ticks advanced so far */
static int               g_current; /* tid being invoked, or SCHED_TID_NONE */

void sched_init(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        g_table[i].fn          = 0;
        g_table[i].arg         = 0;
        g_table[i].priority    = 0;
        g_table[i].state       = SCHED_UNUSED;
        g_table[i].ready_since = 0;
        g_table[i].wake_at     = 0;
    }
    g_clock   = 0;
    g_current = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    int i;

    if (fn == 0 || priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX)
        return SCHED_TID_NONE;

    /* Slots (and therefore tids) are never recycled: zombies keep their slot. */
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_table[i].state == SCHED_UNUSED) {
            g_table[i].fn          = fn;
            g_table[i].arg         = arg;
            g_table[i].priority    = priority;
            g_table[i].state       = SCHED_READY;
            g_table[i].ready_since = g_clock;
            g_table[i].wake_at     = 0;
            return i + 1;
        }
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return SCHED_UNUSED;
    if (g_table[tid - 1].state == SCHED_UNUSED)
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
    t->state   = SCHED_SLEEPING;
    /* The task stays non-READY for the next `ticks` ticks: it becomes READY
     * again on the first tick whose clock is strictly greater than wake_at. */
    t->wake_at = g_clock + (int)ticks;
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

    t->state       = SCHED_READY;
    t->ready_since = g_clock;
    t->wake_at     = 0;
    return 1;
}

void sched_exit(void)
{
    if (g_current == SCHED_TID_NONE)
        return;
    g_table[g_current - 1].state = SCHED_ZOMBIE;
}

int sched_run(int max_ticks)
{
    int advanced;
    int n;

    if (max_ticks < 0)
        return -1;

    advanced = 0;
    for (n = 0; n < max_ticks; n++) {
        int i;
        int best;

        /* A tick always advances the clock, even if nothing is READY. */
        g_clock++;
        advanced++;

        /* Expire finished sleeps before selecting anyone. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            struct sched_task *t = &g_table[i];
            if (t->state == SCHED_SLEEPING && g_clock > t->wake_at) {
                t->state       = SCHED_READY;
                t->ready_since = g_clock;
                t->wake_at     = 0;
            }
        }

        /* Pick the READY task with the highest priority; ties go to the one
         * that has been READY longest, then to the lower tid. */
        best = -1;
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            struct sched_task *t = &g_table[i];

            if (t->state != SCHED_READY)
                continue;
            if (best < 0) {
                best = i;
                continue;
            }
            {
                struct sched_task *b = &g_table[best];
                if (t->priority > b->priority ||
                    (t->priority == b->priority &&
                     (t->ready_since < b->ready_since ||
                      (t->ready_since == b->ready_since && i < best)))) {
                    best = i;
                }
            }
        }

        if (best >= 0) {
            g_current = best + 1;
            g_table[best].fn(g_table[best].arg);
            g_current = SCHED_TID_NONE;
            /* The task itself is responsible for any state change
             * (sched_sleep / sched_exit); a plain return leaves it READY. */
        }
    }

    return advanced;
}
