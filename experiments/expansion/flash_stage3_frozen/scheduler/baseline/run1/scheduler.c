/*
 * Deterministic priority scheduler (single file, no threads, no allocator).
 *
 * Model:
 *   - Fixed table of SCHED_MAX_TASKS slots; the task id is (slot index + 1).
 *   - A "tick" advances the clock by one and invokes at most one READY task
 *     exactly once.
 *   - Selection order: highest priority first, then the task that has been
 *     READY the longest (a readiness stamp order), then the lower task id.
 *   - sched_sleep(n) suspends the caller for the next n ticks; the task is
 *     eligible again at the first tick after those n ticks.
 */

#include "scheduler.h"

#include <limits.h>

#define SCHED_FOREVER   (INT_MAX / 2)

typedef struct {
    sched_task_fn fn;
    void         *arg;
    int           state;        /* SCHED_UNUSED / READY / SLEEPING / ZOMBIE */
    int           priority;     /* clamped to [SCHED_PRIO_MIN, SCHED_PRIO_MAX] */
    int           sleep_until;  /* first tick at which a sleeper may run */
    unsigned long ready_seq;    /* readiness stamp; smaller == ready longer */
} sched_slot;

static sched_slot    g_tasks[SCHED_MAX_TASKS];
static int           g_clock;    /* number of the tick in progress (0 = idle) */
static int           g_current;  /* tid currently being invoked, or NONE */
static unsigned long g_seq;      /* monotonically increasing readiness stamp */

static sched_slot *slot_of(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return NULL;
    return &g_tasks[tid - 1];
}

static void make_ready(sched_slot *t)
{
    t->state = SCHED_READY;
    t->sleep_until = 0;
    t->ready_seq = ++g_seq;
}

/* Any task that could run now or at some later tick? */
static int has_runnable(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_READY || g_tasks[i].state == SCHED_SLEEPING)
            return 1;
    }
    return 0;
}

/* Move every expired sleeper back to READY (in slot order, deterministic). */
static void wake_expired(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        sched_slot *t = &g_tasks[i];
        if (t->state == SCHED_SLEEPING && t->sleep_until <= g_clock)
            make_ready(t);
    }
}

static int pick_ready(void)
{
    int best = -1;
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        const sched_slot *c = &g_tasks[i];
        const sched_slot *b;

        if (c->state != SCHED_READY)
            continue;
        if (best < 0) {
            best = i;
            continue;
        }
        b = &g_tasks[best];
        if (c->priority > b->priority) {
            best = i;
        } else if (c->priority == b->priority) {
            if (c->ready_seq < b->ready_seq)
                best = i;
            else if (c->ready_seq == b->ready_seq && i < best)
                best = i;
        }
    }
    return (best < 0) ? SCHED_TID_NONE : best + 1;
}

void sched_init(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        g_tasks[i].fn = NULL;
        g_tasks[i].arg = NULL;
        g_tasks[i].state = SCHED_UNUSED;
        g_tasks[i].priority = SCHED_PRIO_MIN;
        g_tasks[i].sleep_until = 0;
        g_tasks[i].ready_seq = 0;
    }
    g_clock = 0;
    g_current = SCHED_TID_NONE;
    g_seq = 0;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    int i;

    if (fn == NULL)
        return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN)
        priority = SCHED_PRIO_MIN;
    if (priority > SCHED_PRIO_MAX)
        priority = SCHED_PRIO_MAX;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        sched_slot *t = &g_tasks[i];
        if (t->state != SCHED_UNUSED && t->state != SCHED_ZOMBIE)
            continue;
        t->fn = fn;
        t->arg = arg;
        t->priority = priority;
        t->sleep_until = 0;
        t->state = SCHED_READY;
        t->ready_seq = ++g_seq;
        return i + 1;
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid)
{
    sched_slot *t = slot_of(tid);

    if (t == NULL)
        return SCHED_UNUSED;
    return t->state;
}

int sched_current(void)
{
    return g_current;
}

int sched_sleep(unsigned ticks)
{
    sched_slot *t = slot_of(g_current);
    int wake;

    if (t == NULL || t->state != SCHED_READY)
        return -1;
    if (ticks == 0)
        return 0; /* nothing to wait for: stay READY */

    if (ticks > (unsigned)SCHED_FOREVER)
        wake = SCHED_FOREVER;
    else
        wake = g_clock + (int)ticks + 1;
    if (wake < g_clock)
        wake = SCHED_FOREVER; /* overflow guard */

    t->state = SCHED_SLEEPING;
    t->sleep_until = wake;
    return 0;
}

int sched_wake(int tid)
{
    sched_slot *t = slot_of(tid);

    if (t == NULL || t->state != SCHED_SLEEPING)
        return 0;
    make_ready(t);
    return 1;
}

void sched_exit(void)
{
    sched_slot *t = slot_of(g_current);

    if (t == NULL || t->state != SCHED_READY)
        return;
    t->state = SCHED_ZOMBIE;
    t->sleep_until = 0;
}

int sched_run(int max_ticks)
{
    int advanced = 0;

    if (max_ticks < 0)
        return -1;

    while (advanced < max_ticks) {
        int tid;
        sched_slot *t;
        sched_task_fn fn;
        void *arg;
        int prev_current;

        /* Nothing can ever run again: stop early. */
        if (!has_runnable())
            break;

        g_clock++;
        wake_expired();

        tid = pick_ready();
        if (tid == SCHED_TID_NONE) {
            /* Only sleepers exist: the tick still elapses. */
            advanced++;
            continue;
        }

        t = slot_of(tid);
        fn = t->fn;
        arg = t->arg;
        /* A step that returns without sleeping/exiting is re-readied */
        /* behind tasks of the same priority (FIFO round robin).       */
        t->ready_seq = ++g_seq;

        prev_current = g_current;
        g_current = tid;
        fn(arg);
        g_current = prev_current;

        advanced++;
    }

    return advanced;
}
