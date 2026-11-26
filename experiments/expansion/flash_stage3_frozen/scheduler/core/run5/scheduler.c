/*
 * Deterministic priority scheduler (contract-following implementation).
 *
 * Model
 * -----
 * Single-threaded, no allocation, no signals, no atomics.  All bookkeeping
 * lives in a fixed table of SCHED_MAX_TASKS slots plus a few statics.
 *
 * The caller drives time with sched_run(): every tick the clock advances by
 * one, tasks whose sleep has expired are moved back to READY, and exactly one
 * READY task (if any) is invoked once.
 *
 * Ticks are numbered 1, 2, 3, ...  A task sleeping `n` ticks when invoked
 * during tick k is never invoked in ticks k+1..k+n; it is eligible again from
 * tick k+n+1 on.  A task woken early via sched_wake() is eligible from the
 * next tick on (the current tick has already consumed its single task).
 *
 * Selection: highest priority first, then the task that became READY the
 * earliest (FIFO), then the smallest tid.  A task that returns while still
 * READY is re-queued at the tail of its priority group.
 */

#include "scheduler.h"

#include <limits.h>

typedef struct {
    sched_task_fn fn;            /* entry point                       */
    void *arg;                   /* argument                          */
    int state;                   /* SCHED_* state of this slot        */
    int prio;                    /* priority, SCHED_PRIO_MIN..MAX     */
    unsigned long long seq;      /* order in which it became READY    */
    unsigned long long wake_tick;/* first tick at which sleep expires */
} sched_slot;

static sched_slot g_slots[SCHED_MAX_TASKS];
static unsigned long long g_clock;   /* number of the current tick */
static unsigned long long g_seq;     /* ever increasing ready order */
static int g_current = SCHED_TID_NONE;

/* ------------------------------------------------------------------------- */
/* helpers                                                                   */
/* ------------------------------------------------------------------------- */

static int tid_valid(int tid)
{
    return tid >= 1 && tid <= SCHED_MAX_TASKS;
}

/* First tick at which a task sleeping for `ticks` during the current tick may
 * run again: current_tick + ticks + 1.  Saturates instead of wrapping, so an
 * arbitrarily large (unsigned) request can never cause a premature wake-up. */
static unsigned long long wake_tick_for(unsigned ticks)
{
    unsigned long long delta = (unsigned long long)ticks + 1ULL;

    if (delta > ULLONG_MAX - g_clock) {
        return ULLONG_MAX;
    }
    return g_clock + delta;
}

static int any_ready(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_slots[i].state == SCHED_READY) {
            return 1;
        }
    }
    return 0;
}

static int any_sleeping(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_slots[i].state == SCHED_SLEEPING) {
            return 1;
        }
    }
    return 0;
}

/* Move every sleeping task whose deadline has arrived back to READY. */
static void wake_due(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        sched_slot *s = &g_slots[i];

        if (s->state == SCHED_SLEEPING && s->wake_tick <= g_clock) {
            s->state = SCHED_READY;
            s->seq = ++g_seq;
            s->wake_tick = 0;
        }
    }
}

/* Pick the READY task to run this tick, or SCHED_TID_NONE. */
static int pick_ready(void)
{
    int best = SCHED_TID_NONE;
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        const sched_slot *s = &g_slots[i];

        if (s->state != SCHED_READY) {
            continue;
        }
        if (best == SCHED_TID_NONE) {
            best = i + 1;
            continue;
        }

        {
            const sched_slot *b = &g_slots[best - 1];

            if (s->prio > b->prio) {
                best = i + 1;
            } else if (s->prio == b->prio) {
                if (s->seq < b->seq) {
                    best = i + 1;
                } else if (s->seq == b->seq && (i + 1) < best) {
                    best = i + 1;
                }
            }
        }
    }
    return best;
}

static void invoke(int tid)
{
    sched_slot *s = &g_slots[tid - 1];
    sched_task_fn fn = s->fn;
    void *arg = s->arg;
    int saved = g_current;

    g_current = tid;
    if (fn != NULL) {
        fn(arg);
    }
    g_current = saved;

    /* Still READY after its step: it goes to the back of the ready queue. */
    if (s->state == SCHED_READY) {
        s->seq = ++g_seq;
    }
}

/* ------------------------------------------------------------------------- */
/* public API                                                                */
/* ------------------------------------------------------------------------- */

void sched_init(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        g_slots[i].fn = NULL;
        g_slots[i].arg = NULL;
        g_slots[i].state = SCHED_UNUSED;
        g_slots[i].prio = 0;
        g_slots[i].seq = 0;
        g_slots[i].wake_tick = 0;
    }
    g_clock = 0;
    g_seq = 0;
    g_current = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    int i;

    if (fn == NULL) {
        return SCHED_TID_NONE;
    }
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX) {
        return SCHED_TID_NONE;
    }

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        sched_slot *s = &g_slots[i];

        if (s->state == SCHED_UNUSED || s->state == SCHED_ZOMBIE) {
            s->fn = fn;
            s->arg = arg;
            s->state = SCHED_READY;
            s->prio = priority;
            s->seq = ++g_seq;
            s->wake_tick = 0;
            return i + 1;
        }
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid)
{
    if (!tid_valid(tid)) {
        return SCHED_UNUSED;
    }
    return g_slots[tid - 1].state;
}

int sched_current(void)
{
    return g_current;
}

int sched_sleep(unsigned ticks)
{
    sched_slot *s;

    if (!tid_valid(g_current)) {
        return -1;
    }
    s = &g_slots[g_current - 1];
    if (s->state != SCHED_READY) {
        /* Already exited (or otherwise not runnable): nothing to suspend. */
        return -1;
    }

    s->state = SCHED_SLEEPING;
    s->wake_tick = wake_tick_for(ticks);
    return 0;
}

int sched_wake(int tid)
{
    sched_slot *s;

    if (!tid_valid(tid)) {
        return 0;
    }
    s = &g_slots[tid - 1];
    if (s->state != SCHED_SLEEPING) {
        return 0;
    }

    s->state = SCHED_READY;
    s->seq = ++g_seq;
    s->wake_tick = 0;
    return 1;
}

void sched_exit(void)
{
    sched_slot *s;

    if (!tid_valid(g_current)) {
        return;
    }
    s = &g_slots[g_current - 1];
    if (s->state == SCHED_ZOMBIE) {
        return;
    }

    s->state = SCHED_ZOMBIE;
    s->wake_tick = 0;
}

int sched_run(int max_ticks)
{
    int advanced = 0;

    if (max_ticks < 0) {
        return -1;
    }

    while (advanced < max_ticks) {
        int tid;

        /* Nothing can ever happen again: stop instead of spinning time. */
        if (!any_ready() && !any_sleeping()) {
            break;
        }

        g_clock++;
        wake_due();

        tid = pick_ready();
        if (tid != SCHED_TID_NONE) {
            invoke(tid);
        }
        advanced++;
    }
    return advanced;
}
