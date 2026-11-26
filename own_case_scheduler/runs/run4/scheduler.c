/*
 * A small deterministic priority scheduler.
 *
 * Model (see scheduler.h):
 *   - The caller drives everything with sched_run(): each tick advances the
 *     clock by one and invokes at most one READY task exactly once.
 *   - READY is a persistent state: there is no separate "running" state.  A
 *     task whose function simply returns stays READY and will be selected
 *     again; it calls sched_sleep() to pause and sched_exit() to finish.
 *   - Selection order: higher priority first, then the task that has been
 *     READY the longest (smallest "became ready" tick), then the lower tid.
 *
 * All bookkeeping lives in one fixed static table; no allocator, no threads.
 */

#include "scheduler.h"

typedef struct {
    sched_task_fn fn;        /* task body                       */
    void         *arg;       /* opaque argument                 */
    int           state;     /* SCHED_UNUSED/READY/SLEEPING/ZOMBIE */
    int           prio;      /* SCHED_PRIO_MIN .. SCHED_PRIO_MAX */
    unsigned      ready_at;  /* tick at which it last became READY */
    unsigned      wake_at;   /* tick at which a SLEEPING task becomes READY */
} sched_task;

/* Slot i holds task id i+1 (ids are 1 based).  slot 0 is never used. */
static sched_task table[SCHED_MAX_TASKS];

/* Number of ticks executed so far.  Ticks are numbered 1, 2, 3, ... */
static unsigned clock_ticks;

/* Task currently being invoked, or SCHED_TID_NONE outside a task. */
static int running_tid;

static int tid_valid(int tid)
{
    return tid >= 1 && tid <= SCHED_MAX_TASKS;
}

void sched_init(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        table[i].fn       = NULL;
        table[i].arg      = NULL;
        table[i].state    = SCHED_UNUSED;
        table[i].prio     = SCHED_PRIO_MIN;
        table[i].ready_at = 0;
        table[i].wake_at  = 0;
    }
    clock_ticks = 0;
    running_tid = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    int i;

    if (fn == NULL)
        return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX)
        return SCHED_TID_NONE;

    /* Take the lowest free slot.  ZOMBIE slots stay occupied forever, so the
     * state of an exited task never changes and ids are not recycled. */
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (table[i].state == SCHED_UNUSED) {
            table[i].fn       = fn;
            table[i].arg      = arg;
            table[i].prio     = priority;
            table[i].state    = SCHED_READY;
            table[i].ready_at = clock_ticks;
            table[i].wake_at  = 0;
            return i + 1;
        }
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid)
{
    if (!tid_valid(tid))
        return SCHED_UNUSED;
    return table[tid - 1].state;
}

int sched_current(void)
{
    return running_tid;
}

int sched_sleep(unsigned ticks)
{
    unsigned long long wake;

    if (running_tid == SCHED_TID_NONE)
        return -1;

    if (ticks == 0)
        return 0;   /* suspend for no ticks: the task stays READY */

    /* The caller is running during the current tick; it must miss the next
     * `ticks` ticks and become READY again at the start of tick
     * clock + ticks + 1. */
    wake = (unsigned long long)clock_ticks + (unsigned long long)ticks + 1ULL;
    if (wake > 0xFFFFFFFFULL)
        wake = 0xFFFFFFFFULL;

    table[running_tid - 1].state   = SCHED_SLEEPING;
    table[running_tid - 1].wake_at = (unsigned)wake;
    return 0;
}

int sched_wake(int tid)
{
    if (!tid_valid(tid))
        return 0;
    if (table[tid - 1].state != SCHED_SLEEPING)
        return 0;

    table[tid - 1].state    = SCHED_READY;
    table[tid - 1].ready_at = clock_ticks;
    table[tid - 1].wake_at  = 0;
    return 1;
}

void sched_exit(void)
{
    if (running_tid == SCHED_TID_NONE)
        return;
    table[running_tid - 1].state = SCHED_ZOMBIE;
}

/* Best READY task: highest priority, then longest READY, then lowest id. */
static int select_task(void)
{
    int best = SCHED_TID_NONE;
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (table[i].state != SCHED_READY)
            continue;
        if (best == SCHED_TID_NONE) {
            best = i;
            continue;
        }
        if (table[i].prio > table[best].prio) {
            best = i;
        } else if (table[i].prio == table[best].prio) {
            if (table[i].ready_at < table[best].ready_at)
                best = i;
            else if (table[i].ready_at == table[best].ready_at && i < best)
                best = i;
        }
    }
    return (best == SCHED_TID_NONE) ? SCHED_TID_NONE : best + 1;
}

/* Is there anything the clock can still affect? */
static int any_activity(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (table[i].state == SCHED_READY || table[i].state == SCHED_SLEEPING)
            return 1;
    }
    return 0;
}

int sched_run(int max_ticks)
{
    int done = 0;

    if (max_ticks < 0)
        return -1;

    while (done < max_ticks) {
        int tid;
        int i;

        /* Nothing READY and nothing sleeping: further ticks cannot do any
         * work, so stop early and report the ticks actually advanced. */
        if (!any_activity())
            break;

        clock_ticks++;
        done++;

        /* Release sleepers whose deadline has arrived. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (table[i].state == SCHED_SLEEPING &&
                table[i].wake_at <= clock_ticks) {
                table[i].state    = SCHED_READY;
                table[i].ready_at = clock_ticks;
                table[i].wake_at  = 0;
            }
        }

        tid = select_task();
        if (tid != SCHED_TID_NONE) {
            int prev = running_tid;

            running_tid = tid;
            table[tid - 1].fn(table[tid - 1].arg);
            running_tid = prev;   /* nested/outer context restored */
        }
    }
    return done;
}
