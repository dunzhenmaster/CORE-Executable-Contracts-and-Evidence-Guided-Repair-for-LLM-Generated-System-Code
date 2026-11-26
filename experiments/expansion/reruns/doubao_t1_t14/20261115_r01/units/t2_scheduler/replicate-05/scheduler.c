#include "scheduler.h"

/*
 * Fixed-table, tick-driven cooperative priority scheduler.
 *
 * State layout:
 *   - One static `struct task_slot` per table entry (SCHED_MAX_TASKS slots).
 *   - Task ids are 1-based: tid == slot index + 1.
 *   - Each slot holds the function/argument, priority, lifecycle state,
 *     a monotonic READY ordering stamp, and the last tick of a sleep.
 *   - File-scope statics own the running-task id, the tick clock and the
 *     monotonic stamp counter. No allocation, threads, signals or I/O.
 */

struct task_slot {
    sched_task_fn fn;        /* task step function; NULL while unused   */
    void *arg;               /* opaque argument passed to fn            */
    int priority;            /* SCHED_PRIO_MIN..SCHED_PRIO_MAX          */
    int state;               /* SCHED_UNUSED/READY/SLEEPING/ZOMBIE      */
    unsigned long long seq;  /* READY ordering stamp; smaller = older   */
    long long wake_tick;     /* last tick on which the task stays asleep */
};

static struct task_slot sched_table[SCHED_MAX_TASKS];
static int sched_current_tid = SCHED_TID_NONE;
static long long sched_clock = 0;
static unsigned long long sched_seq = 0;

void sched_init(void)
{
    for (int i = 0; i < SCHED_MAX_TASKS; i++) {
        sched_table[i].fn = 0;
        sched_table[i].arg = 0;
        sched_table[i].priority = 0;
        sched_table[i].state = SCHED_UNUSED;
        sched_table[i].seq = 0;
        sched_table[i].wake_tick = 0;
    }
    sched_current_tid = SCHED_TID_NONE;
    sched_clock = 0;
    sched_seq = 0;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    if (fn == 0 || priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX)
        return SCHED_TID_NONE;

    for (int i = 0; i < SCHED_MAX_TASKS; i++) {
        if (sched_table[i].state != SCHED_UNUSED)
            continue;

        sched_table[i].fn = fn;
        sched_table[i].arg = arg;
        sched_table[i].priority = priority;
        sched_table[i].state = SCHED_READY;
        sched_table[i].seq = ++sched_seq;
        sched_table[i].wake_tick = 0;
        return i + 1;
    }

    return SCHED_TID_NONE; /* table full */
}

int sched_state(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return SCHED_UNUSED;
    return sched_table[tid - 1].state;
}

int sched_current(void)
{
    return sched_current_tid;
}

int sched_sleep(unsigned ticks)
{
    if (sched_current_tid == SCHED_TID_NONE)
        return -1;

    struct task_slot *t = &sched_table[sched_current_tid - 1];

    /* A zero-length suspension is no suspension at all: stay READY. */
    if (ticks == 0)
        return 0;

    /*
     * Called during tick sched_clock. The task remains SLEEPING for the
     * next `ticks` ticks and becomes READY again on tick
     * sched_clock + ticks + 1. wake_tick records the last tick it sleeps.
     */
    t->state = SCHED_SLEEPING;
    t->wake_tick = sched_clock + (long long)ticks;
    return 0;
}

int sched_wake(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return 0;

    struct task_slot *t = &sched_table[tid - 1];
    if (t->state != SCHED_SLEEPING)
        return 0;

    t->state = SCHED_READY;
    t->wake_tick = 0;
    t->seq = ++sched_seq;
    return 1;
}

void sched_exit(void)
{
    if (sched_current_tid == SCHED_TID_NONE)
        return;
    sched_table[sched_current_tid - 1].state = SCHED_ZOMBIE;
}

/* Pick the READY slot: highest priority, then oldest READY stamp, then tid. */
static int sched_pick(void)
{
    int best = -1;

    for (int i = 0; i < SCHED_MAX_TASKS; i++) {
        const struct task_slot *t = &sched_table[i];
        if (t->state != SCHED_READY)
            continue;

        if (best < 0) {
            best = i;
            continue;
        }
        const struct task_slot *b = &sched_table[best];
        if (t->priority > b->priority ||
            (t->priority == b->priority &&
             (t->seq < b->seq || (t->seq == b->seq && i < best)))) {
            best = i;
        }
    }
    return best;
}

int sched_run(int max_ticks)
{
    if (max_ticks < 0)
        return -1;

    int advanced = 0;

    for (int n = 0; n < max_ticks; n++) {
        /* Every loop iteration is one tick, numbered from 1 upward. The
         * clock advances even when nothing is READY so sleeps can expire. */
        sched_clock++;
        advanced++;

        /* Expire finished sleeps before selecting. */
        for (int i = 0; i < SCHED_MAX_TASKS; i++) {
            struct task_slot *t = &sched_table[i];
            if (t->state == SCHED_SLEEPING && t->wake_tick < sched_clock) {
                t->state = SCHED_READY;
                t->wake_tick = 0;
                t->seq = ++sched_seq;
            }
        }

        int slot = sched_pick();
        if (slot < 0)
            continue;

        struct task_slot *t = &sched_table[slot];
        sched_current_tid = slot + 1;
        t->fn(t->arg);
        sched_current_tid = SCHED_TID_NONE;

        /*
         * If the step simply returned, the task stays READY but moves to
         * the back of its priority class (round-robin fairness). A task
         * that slept or exited keeps the state it set for itself.
         */
        if (t->state == SCHED_READY)
            t->seq = ++sched_seq;
    }

    return advanced;
}
