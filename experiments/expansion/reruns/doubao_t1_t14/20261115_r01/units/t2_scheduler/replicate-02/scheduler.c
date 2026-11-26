#include "scheduler.h"

/*
 * Fixed-table, tick-driven priority scheduler.
 *
 * All state lives in the static task table plus a few file-scope scalars:
 * no allocator, no threads, no signals, no I/O.
 */

typedef struct {
    sched_task_fn fn;       /* task entry function, NULL on unused slots   */
    void         *arg;      /* opaque argument passed to fn                */
    int           prio;     /* SCHED_PRIO_MIN..SCHED_PRIO_MAX              */
    int           state;    /* SCHED_UNUSED/READY/SLEEPING/ZOMBIE          */
    int           wake_at;  /* sleeping task becomes READY once the
                               clock is strictly greater than this tick    */
    unsigned long ready_seq;/* monotonic stamp of the last READY entry;
                               smaller = READY for longer                  */
} task_t;

static task_t        tasks[SCHED_MAX_TASKS];
static int           clock_ticks;   /* number of ticks executed so far */
static int           current_tid;   /* tid being invoked, or NONE      */
static unsigned long seq_counter;   /* source of ready_seq stamps      */

/* Move a slot to READY and stamp when it became READY. */
static void mark_ready(int idx)
{
    tasks[idx].state     = SCHED_READY;
    tasks[idx].ready_seq = seq_counter++;
}

void sched_init(void)
{
    for (int i = 0; i < SCHED_MAX_TASKS; i++) {
        tasks[i].fn       = (sched_task_fn)0;
        tasks[i].arg      = (void *)0;
        tasks[i].prio     = SCHED_PRIO_MIN;
        tasks[i].state    = SCHED_UNUSED;
        tasks[i].wake_at  = 0;
        tasks[i].ready_seq = 0;
    }
    clock_ticks = 0;
    current_tid = SCHED_TID_NONE;
    seq_counter = 0;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    if (fn == (sched_task_fn)0)
        return SCHED_TID_NONE;

    /* Keep priorities inside the documented band. */
    if (priority < SCHED_PRIO_MIN)
        priority = SCHED_PRIO_MIN;
    if (priority > SCHED_PRIO_MAX)
        priority = SCHED_PRIO_MAX;

    for (int i = 0; i < SCHED_MAX_TASKS; i++) {
        if (tasks[i].state == SCHED_UNUSED) {
            tasks[i].fn      = fn;
            tasks[i].arg     = arg;
            tasks[i].prio    = priority;
            tasks[i].wake_at = 0;
            mark_ready(i);
            return i + 1;          /* task ids are 1-based */
        }
    }
    return SCHED_TID_NONE;         /* table full */
}

int sched_state(int tid)
{
    int idx = tid - 1;

    if (tid < 1 || idx >= SCHED_MAX_TASKS)
        return SCHED_UNUSED;
    return tasks[idx].state;
}

int sched_current(void)
{
    return current_tid;
}

int sched_sleep(unsigned ticks)
{
    int idx;

    if (current_tid == SCHED_TID_NONE)
        return -1;

    idx = current_tid - 1;
    tasks[idx].state   = SCHED_SLEEPING;
    /* Sleeping for the next `ticks` ticks: a task that sleeps at tick N is
     * not selectable during ticks N+1 .. N+ticks, and is READY again once
     * the clock passes N+ticks (see expiry check in sched_run). */
    tasks[idx].wake_at = clock_ticks + (int)ticks;
    return 0;
}

int sched_wake(int tid)
{
    int idx = tid - 1;

    if (tid < 1 || idx >= SCHED_MAX_TASKS)
        return 0;
    if (tasks[idx].state != SCHED_SLEEPING)
        return 0;

    mark_ready(idx);
    return 1;
}

void sched_exit(void)
{
    if (current_tid == SCHED_TID_NONE)
        return;
    tasks[current_tid - 1].state = SCHED_ZOMBIE;
}

int sched_run(int max_ticks)
{
    int advanced = 0;

    if (max_ticks < 0)
        return -1;

    for (int t = 0; t < max_ticks; t++) {
        /* One tick: advance the clock first (ticks are 1, 2, 3, ...). */
        clock_ticks++;
        advanced++;

        /* Expire sleeps before selecting. A sleeper wakes once the clock
         * is strictly past its wake tick, so sleep(n) really skips n ticks. */
        for (int i = 0; i < SCHED_MAX_TASKS; i++) {
            if (tasks[i].state == SCHED_SLEEPING &&
                clock_ticks > tasks[i].wake_at) {
                mark_ready(i);
            }
        }

        /* Pick the READY task with the highest priority; break ties by the
         * oldest READY entry stamp, then by the lower task id. */
        int best = -1;
        for (int i = 0; i < SCHED_MAX_TASKS; i++) {
            if (tasks[i].state != SCHED_READY)
                continue;
            if (best < 0) {
                best = i;
                continue;
            }
            if (tasks[i].prio > tasks[best].prio ||
                (tasks[i].prio == tasks[best].prio &&
                 (tasks[i].ready_seq < tasks[best].ready_seq ||
                  (tasks[i].ready_seq == tasks[best].ready_seq &&
                   i < best)))) {
                best = i;
            }
        }

        /* Exactly one READY task is invoked per tick; if none is READY the
         * tick still advances (sleeping tasks need clock progress to wake). */
        if (best >= 0) {
            current_tid = best + 1;
            tasks[best].fn(tasks[best].arg);
            current_tid = SCHED_TID_NONE;
        }
    }

    return advanced;
}
