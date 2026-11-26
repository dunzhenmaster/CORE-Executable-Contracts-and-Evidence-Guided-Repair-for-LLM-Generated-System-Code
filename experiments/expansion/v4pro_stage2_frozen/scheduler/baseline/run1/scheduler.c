/*
 * scheduler.c - deterministic priority scheduler driven by explicit ticks.
 *
 * Model (from scheduler.h): one tick advances the clock by one and invokes
 * exactly one READY task's function, if any task is READY.  Selection order:
 *  1. highest priority first,
 *  2. among equal priorities, the task READY the longest (earliest ready_at),
 *  3. remaining ties broken by the lower task id.
 * A task function is a step: returning leaves the task READY (it rejoins the
 * back of its priority level); sched_sleep() pauses it; sched_exit() finishes it.
 *
 * All bookkeeping lives in the fixed task table plus a few module statics.
 * No allocation, threads, signals, atomics or file I/O are used.
 */

#include "scheduler.h"

typedef struct {
    sched_task_fn fn;
    void        *arg;
    int          state;      /* SCHED_UNUSED / SCHED_READY / SCHED_SLEEPING / SCHED_ZOMBIE */
    int          prio;       /* 0 .. SCHED_PRIO_MAX */
    unsigned long wake_tick; /* valid while SLEEPING: stays asleep while clock <= wake_tick */
    unsigned long ready_at;  /* tick at which the task (re)entered READY */
} sched_slot;

static sched_slot sched_table[SCHED_MAX_TASKS];
static unsigned long sched_clock;
static int current_tid = SCHED_TID_NONE;

void sched_init(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        sched_table[i].fn        = NULL;
        sched_table[i].arg       = NULL;
        sched_table[i].state     = SCHED_UNUSED;
        sched_table[i].prio      = SCHED_PRIO_MIN;
        sched_table[i].wake_tick = 0;
        sched_table[i].ready_at  = 0;
    }
    sched_clock = 0;
    current_tid = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    int i;

    if (fn == NULL) {
        return SCHED_TID_NONE;      /* a task without a body cannot run */
    }

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (sched_table[i].state == SCHED_UNUSED) {
            break;
        }
    }
    if (i == SCHED_MAX_TASKS) {
        return SCHED_TID_NONE;      /* table full */
    }

    if (priority < SCHED_PRIO_MIN) {
        priority = SCHED_PRIO_MIN;
    } else if (priority > SCHED_PRIO_MAX) {
        priority = SCHED_PRIO_MAX;
    }

    sched_table[i].fn        = fn;
    sched_table[i].arg       = arg;
    sched_table[i].state     = SCHED_READY;
    sched_table[i].prio      = priority;
    sched_table[i].wake_tick = 0;
    sched_table[i].ready_at  = sched_clock;

    return i + 1;   /* task ids start at 1 */
}

int sched_state(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS) {
        return SCHED_UNUSED;
    }
    return sched_table[tid - 1].state;
}

int sched_current(void)
{
    return current_tid;
}

int sched_sleep(unsigned ticks)
{
    if (current_tid == SCHED_TID_NONE) {
        return -1;
    }
    if (ticks == 0) {
        return 0;   /* nothing to suspend for */
    }

    sched_table[current_tid - 1].state     = SCHED_SLEEPING;
    sched_table[current_tid - 1].wake_tick = sched_clock + (unsigned long)ticks;
    return 0;
}

int sched_wake(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS) {
        return 0;
    }
    if (sched_table[tid - 1].state != SCHED_SLEEPING) {
        return 0;
    }

    sched_table[tid - 1].state     = SCHED_READY;
    sched_table[tid - 1].wake_tick = 0;
    sched_table[tid - 1].ready_at  = sched_clock;
    return 1;
}

void sched_exit(void)
{
    if (current_tid == SCHED_TID_NONE) {
        return;
    }
    sched_table[current_tid - 1].state = SCHED_ZOMBIE;
    current_tid = SCHED_TID_NONE;
}

/* Pick the READY task to run this tick, or -1 if none is READY. */
static int sched_pick(void)
{
    int best = -1;
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (sched_table[i].state != SCHED_READY) {
            continue;
        }
        if (best < 0) {
            best = i;
            continue;
        }
        if (sched_table[i].prio != sched_table[best].prio) {
            if (sched_table[i].prio > sched_table[best].prio) {
                best = i;
            }
            continue;
        }
        if (sched_table[i].ready_at != sched_table[best].ready_at) {
            if (sched_table[i].ready_at < sched_table[best].ready_at) {
                best = i;
            }
            continue;
        }
        if (i < best) {
            best = i;
        }
    }
    return best;
}

int sched_run(int max_ticks)
{
    int advanced = 0;

    if (max_ticks < 0) {
        return -1;
    }

    while (advanced < max_ticks) {
        int i;
        int alive = 0;
        int best;

        /* Nothing READY and nothing SLEEPING: no task can ever run again,
         * so there is no point advancing the clock further. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (sched_table[i].state == SCHED_READY ||
                sched_table[i].state == SCHED_SLEEPING) {
                alive = 1;
                break;
            }
        }
        if (!alive) {
            break;
        }

        /* One tick: advance the clock, then expire elapsed sleeps. */
        sched_clock++;
        advanced++;

        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (sched_table[i].state == SCHED_SLEEPING &&
                sched_clock > sched_table[i].wake_tick) {
                sched_table[i].state     = SCHED_READY;
                sched_table[i].wake_tick = 0;
                sched_table[i].ready_at  = sched_clock;
            }
        }

        /* Invoke exactly one READY task, if any. */
        best = sched_pick();
        if (best >= 0) {
            int prev = current_tid;

            current_tid = best + 1;
            sched_table[best].fn(sched_table[best].arg);
            current_tid = prev;

            /* Still READY after its step: it rejoins the back of its
             * priority level (round robin among equal priorities). */
            if (sched_table[best].state == SCHED_READY) {
                sched_table[best].ready_at = sched_clock;
            }
        }
    }

    return advanced;
}
