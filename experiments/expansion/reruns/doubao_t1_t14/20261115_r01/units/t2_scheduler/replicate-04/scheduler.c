#include "scheduler.h"

/*
 * Fixed-table cooperative scheduler.
 *
 * One slot per task; task id == slot index + 1. All state lives in file-scope
 * statics: no allocation, no OS services.
 *
 * Tick model (ticks are numbered 1, 2, 3, ...):
 *   1. the clock advances by one;
 *   2. sleeping tasks whose sleep has expired become READY;
 *   3. the best READY task (highest priority, then longest READY, then lowest
 *      id) is invoked exactly once; if no task is READY the tick still
 *      advances the clock so that sleeps can expire.
 *
 * sched_sleep(n) at tick C suspends the caller for the next n ticks
 * (C+1 .. C+n); the task becomes READY again at tick C+n+1.
 */

struct sched_task {
    int            state;     /* SCHED_UNUSED / READY / SLEEPING / ZOMBIE */
    sched_task_fn  fn;
    void          *arg;
    int            priority;
    long long      ready_at;  /* tick at which the task last became READY */
    long long      wake_at;   /* tick at which a sleeping task wakes */
};

static struct sched_task sched_table[SCHED_MAX_TASKS];
static long long         sched_clock;   /* number of ticks completed */
static int               sched_running; /* tid running now, or SCHED_TID_NONE */

void sched_init(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        sched_table[i].state    = SCHED_UNUSED;
        sched_table[i].fn       = 0;
        sched_table[i].arg      = 0;
        sched_table[i].priority = 0;
        sched_table[i].ready_at = 0;
        sched_table[i].wake_at  = 0;
    }
    sched_clock   = 0;
    sched_running = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    int i;

    if (fn == 0)
        return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX)
        return SCHED_TID_NONE;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (sched_table[i].state == SCHED_UNUSED) {
            sched_table[i].state    = SCHED_READY;
            sched_table[i].fn       = fn;
            sched_table[i].arg      = arg;
            sched_table[i].priority = priority;
            sched_table[i].ready_at = sched_clock;
            sched_table[i].wake_at  = 0;
            return i + 1;
        }
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return SCHED_UNUSED;
    return sched_table[tid - 1].state;
}

int sched_current(void)
{
    return sched_running;
}

int sched_sleep(unsigned ticks)
{
    struct sched_task *t;

    if (sched_running == SCHED_TID_NONE)
        return -1;

    t = &sched_table[sched_running - 1];
    t->state   = SCHED_SLEEPING;
    /* Not selectable during the next `ticks` ticks; READY again after them. */
    t->wake_at = sched_clock + (long long)ticks + 1;
    return 0;
}

int sched_wake(int tid)
{
    struct sched_task *t;

    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return 0;

    t = &sched_table[tid - 1];
    if (t->state != SCHED_SLEEPING)
        return 0;

    t->state    = SCHED_READY;
    t->ready_at = sched_clock;
    return 1;
}

void sched_exit(void)
{
    if (sched_running == SCHED_TID_NONE)
        return;
    sched_table[sched_running - 1].state = SCHED_ZOMBIE;
}

int sched_run(int max_ticks)
{
    int advanced;
    int i;

    if (max_ticks < 0)
        return -1;

    for (advanced = 0; advanced < max_ticks; advanced++) {
        int best;

        sched_clock++;

        /* Expire finished sleeps before selecting. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            struct sched_task *t = &sched_table[i];
            if (t->state == SCHED_SLEEPING && sched_clock >= t->wake_at) {
                t->state    = SCHED_READY;
                t->ready_at = sched_clock;
            }
        }

        /* Pick the READY task: highest priority, longest READY, lowest id. */
        best = SCHED_TID_NONE;
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            struct sched_task *t = &sched_table[i];
            if (t->state != SCHED_READY)
                continue;
            if (best == SCHED_TID_NONE) {
                best = i;
                continue;
            }
            if (t->priority > sched_table[best].priority ||
                (t->priority == sched_table[best].priority &&
                 (t->ready_at < sched_table[best].ready_at ||
                  (t->ready_at == sched_table[best].ready_at && i < best)))) {
                best = i;
            }
        }

        if (best != SCHED_TID_NONE) {
            /* Dispatch refreshes readiness: a task that ran goes to the back
             * of its priority band, giving FIFO order among equals. */
            sched_table[best].ready_at = sched_clock;
            sched_running = best + 1;
            sched_table[best].fn(sched_table[best].arg);
            sched_running = SCHED_TID_NONE;
        }
    }

    return advanced;
}
