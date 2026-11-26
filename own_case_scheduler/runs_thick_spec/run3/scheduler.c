/*
 * scheduler.c -- a small deterministic priority scheduler.
 *
 * No threads, no signals, no dynamic allocation: all bookkeeping lives in a
 * fixed table of SCHED_MAX_TASKS slots plus a couple of file-scope statics.
 *
 * The scheduler is driven by sched_run(): every tick advances the clock by
 * one and invokes at most one READY task once.
 *
 * Selection policy (per tick):
 *   1. highest priority,
 *   2. among equal priority, the task whose FIFO stamp (the tick at which it
 *      last became/last was placed in the ready order) is the oldest,
 *   3. remaining ties: lower task id first.
 *
 * A task that is invoked and simply returns leaves its state READY and its
 * FIFO stamp is refreshed, so it goes to the back of its priority order
 * (round-robin among equals).  A running task gets a fresh stamp on selection,
 * which is why a plain return -- like sched_sleep(0) -- yields to equal
 * priority peers that have been waiting longer.
 */

#include "scheduler.h"
#include <stddef.h>

typedef struct {
    sched_task_fn      fn;          /* NULL when the slot is unused */
    void              *arg;
    int                priority;    /* [SCHED_PRIO_MIN, SCHED_PRIO_MAX] */
    int                state;       /* SCHED_UNUSED / READY / SLEEPING / ZOMBIE */
    unsigned long long ready_at;    /* FIFO stamp: tick it entered ready order */
    unsigned long long sleep_until; /* SLEEPING: eligible when clock > this   */
} sched_task_t;

static sched_task_t        s_tasks[SCHED_MAX_TASKS];
static unsigned long long  s_clock;      /* number of ticks advanced so far */
static int                 s_current;    /* tid being invoked, else NONE */

/* Map a task id to its slot index, or -1 when the id is unknown. */
static int slot_of(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return -1;
    return tid - 1;
}

void sched_init(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        s_tasks[i].fn          = NULL;
        s_tasks[i].arg         = NULL;
        s_tasks[i].priority    = 0;
        s_tasks[i].state       = SCHED_UNUSED;
        s_tasks[i].ready_at    = 0;
        s_tasks[i].sleep_until = 0;
    }
    s_clock   = 0;
    s_current = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    int i;

    if (fn == NULL)
        return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX)
        return SCHED_TID_NONE;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        /* A never-used slot or the slot of an exited (zombie) task. */
        if (s_tasks[i].state == SCHED_UNUSED || s_tasks[i].state == SCHED_ZOMBIE) {
            s_tasks[i].fn          = fn;
            s_tasks[i].arg         = arg;
            s_tasks[i].priority    = priority;
            s_tasks[i].state       = SCHED_READY;
            s_tasks[i].ready_at    = s_clock;
            s_tasks[i].sleep_until = 0;
            return i + 1;               /* task ids are >= 1 */
        }
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid)
{
    int i = slot_of(tid);

    if (i < 0)
        return SCHED_UNUSED;
    return s_tasks[i].state;
}

int sched_current(void)
{
    return s_current;
}

int sched_sleep(unsigned ticks)
{
    int i;

    if (s_current == SCHED_TID_NONE)
        return -1;
    i = slot_of(s_current);
    if (i < 0)
        return -1;

    if (ticks == 0) {
        /* Skip no tick: stay READY and eligible on the next tick. */
        return 0;
    }

    s_tasks[i].state       = SCHED_SLEEPING;
    /* Not invoked during the next `ticks` ticks; eligible from tick k+n+1.
     * 64-bit arithmetic keeps huge unsigned values from wrapping. */
    s_tasks[i].sleep_until = s_clock + (unsigned long long)ticks;
    return 0;
}

int sched_wake(int tid)
{
    int i = slot_of(tid);

    if (i < 0)
        return 0;
    if (s_tasks[i].state != SCHED_SLEEPING)
        return 0;

    /* Discard the remaining sleep: READY and eligible from the next tick. */
    s_tasks[i].state       = SCHED_READY;
    s_tasks[i].ready_at    = s_clock;
    s_tasks[i].sleep_until = 0;
    return 1;
}

void sched_exit(void)
{
    int i;

    if (s_current == SCHED_TID_NONE)
        return;
    i = slot_of(s_current);
    if (i < 0)
        return;

    s_tasks[i].state       = SCHED_ZOMBIE;   /* never selectable again */
    s_tasks[i].sleep_until = 0;
}

/* Is any task currently READY? */
static int any_ready(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++)
        if (s_tasks[i].state == SCHED_READY)
            return 1;
    return 0;
}

/* Is any task currently SLEEPING? */
static int any_sleeping(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++)
        if (s_tasks[i].state == SCHED_SLEEPING)
            return 1;
    return 0;
}

/* Move every sleeper whose sleep has expired into READY. */
static void wake_expired(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (s_tasks[i].state == SCHED_SLEEPING &&
            s_clock > s_tasks[i].sleep_until) {
            s_tasks[i].state       = SCHED_READY;
            s_tasks[i].ready_at    = s_clock;
            s_tasks[i].sleep_until = 0;
        }
    }
}

/* Pick the highest priority READY task; ties by oldest FIFO stamp, then by
 * lowest slot index (lowest id).  Returns the tid or SCHED_TID_NONE. */
static int pick_ready(void)
{
    int best = -1;
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (s_tasks[i].state != SCHED_READY)
            continue;
        if (best < 0) {
            best = i;
            continue;
        }
        if (s_tasks[i].priority > s_tasks[best].priority) {
            best = i;
        } else if (s_tasks[i].priority == s_tasks[best].priority) {
            if (s_tasks[i].ready_at < s_tasks[best].ready_at)
                best = i;
            /* equal stamps: ascending scan already preferred the lower id */
        }
    }
    return (best < 0) ? SCHED_TID_NONE : best + 1;
}

int sched_run(int max_ticks)
{
    int advanced = 0;

    if (max_ticks < 0)
        return -1;

    while (advanced < max_ticks) {
        /* Nothing runnable now and nothing that could wake up later. */
        if (!any_ready() && !any_sleeping())
            break;

        s_clock++;
        wake_expired();

        int tid = pick_ready();
        if (tid != SCHED_TID_NONE) {
            int i = slot_of(tid);

            /* Round-robin: the selected task goes to the back of its
             * priority order (a fresh FIFO stamp). */
            s_tasks[i].ready_at = s_clock;
            s_current = tid;
            s_tasks[i].fn(s_tasks[i].arg);
            s_current = SCHED_TID_NONE;
        }

        advanced++;
    }

    return advanced;
}
