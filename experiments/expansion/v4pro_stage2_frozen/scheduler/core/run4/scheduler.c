/*
 * scheduler.c — deterministic priority scheduler, T2 contract.
 *
 * Single-threaded, tick-driven. The caller advances the clock with
 * sched_run(); each tick invokes at most one READY task function once.
 * All bookkeeping lives in the fixed task table and module statics:
 * no allocator, no threads, no signals.
 */
#include "scheduler.h"

#include <stdint.h>

typedef struct {
    int            state;      /* SCHED_UNUSED / READY / SLEEPING / ZOMBIE */
    int            prio;       /* SCHED_PRIO_MIN..SCHED_PRIO_MAX          */
    sched_task_fn  fn;
    void          *arg;
    uint64_t       ready_seq;  /* FIFO position: order task became READY   */
    uint64_t       wake_tick;  /* first tick a SLEEPING task is selectable */
} task_slot_t;

static task_slot_t g_tasks[SCHED_MAX_TASKS]; /* g_tasks[i] holds tid i+1 */
static uint64_t    g_tick;   /* current tick number; 0 before the first tick */
static uint64_t    g_seq;    /* monotonic "became READY" ordering counter    */
static int         g_current;/* SCHED_TID_NONE outside any task function     */

static int slot_is(int idx, int state)
{
    return g_tasks[idx].state == state;
}

static int any_ready(void)
{
    for (int i = 0; i < SCHED_MAX_TASKS; i++)
        if (slot_is(i, SCHED_READY)) return 1;
    return 0;
}

static int any_sleeping(void)
{
    for (int i = 0; i < SCHED_MAX_TASKS; i++)
        if (slot_is(i, SCHED_SLEEPING)) return 1;
    return 0;
}

/* Highest priority first; among equal priorities the task that became READY
 * earliest (FIFO); remaining ties broken by the smaller tid. */
static int select_ready(void)
{
    int best = -1;
    for (int i = 0; i < SCHED_MAX_TASKS; i++) {
        if (!slot_is(i, SCHED_READY)) continue;
        if (best < 0) {
            best = i;
            continue;
        }
        if (g_tasks[i].prio > g_tasks[best].prio) {
            best = i;
            continue;
        }
        if (g_tasks[i].prio == g_tasks[best].prio) {
            if (g_tasks[i].ready_seq < g_tasks[best].ready_seq) {
                best = i;
            } else if (g_tasks[i].ready_seq == g_tasks[best].ready_seq &&
                       i < best) {
                best = i;
            }
        }
    }
    return best;
}

void sched_init(void)
{
    for (int i = 0; i < SCHED_MAX_TASKS; i++) {
        g_tasks[i].state     = SCHED_UNUSED;
        g_tasks[i].prio      = 0;
        g_tasks[i].fn        = NULL;
        g_tasks[i].arg       = NULL;
        g_tasks[i].ready_seq = 0;
        g_tasks[i].wake_tick = 0;
    }
    g_tick    = 0;
    g_seq     = 0;
    g_current = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    if (fn == NULL) return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX)
        return SCHED_TID_NONE;

    int slot = -1;
    for (int i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_UNUSED ||
            g_tasks[i].state == SCHED_ZOMBIE) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return SCHED_TID_NONE; /* table full */

    g_tasks[slot].state     = SCHED_READY;
    g_tasks[slot].prio      = priority;
    g_tasks[slot].fn        = fn;
    g_tasks[slot].arg       = arg;
    g_tasks[slot].ready_seq = g_seq++;
    g_tasks[slot].wake_tick = 0;
    return slot + 1;
}

int sched_state(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS) return SCHED_UNUSED;
    return g_tasks[tid - 1].state;
}

int sched_current(void)
{
    return g_current;
}

int sched_sleep(unsigned ticks)
{
    if (g_current == SCHED_TID_NONE) return -1; /* outside a task */

    task_slot_t *t = &g_tasks[g_current - 1];
    if (t->state == SCHED_ZOMBIE) return 0;     /* exited: never runs again */
    if (ticks == 0) return 0;                   /* skips no tick: stays READY */

    /* Sleeping at tick k with n ticks: not callable during k+1..k+n and
     * selectable from tick k+n+1. uint64 arithmetic cannot wrap a large
     * unsigned n into an immediate wake-up. */
    t->state     = SCHED_SLEEPING;
    t->wake_tick = g_tick + (uint64_t)ticks + 1;
    return 0;
}

int sched_wake(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS) return 0;

    task_slot_t *t = &g_tasks[tid - 1];
    if (t->state != SCHED_SLEEPING) return 0; /* READY / ZOMBIE / UNUSED */

    t->state     = SCHED_READY;
    t->wake_tick = 0;                         /* discard remaining sleep */
    t->ready_seq = g_seq++;
    return 1;
}

void sched_exit(void)
{
    if (g_current == SCHED_TID_NONE) return; /* no side effect outside a task */
    g_tasks[g_current - 1].state = SCHED_ZOMBIE;
}

int sched_run(int max_ticks)
{
    int advanced = 0;

    if (max_ticks < 0) return -1;

    for (int i = 0; i < max_ticks; i++) {
        /* Early stop: with nothing READY and nothing SLEEPING, no task can
         * ever run or wake again. */
        if (!any_ready() && !any_sleeping()) break;

        g_tick++;

        /* Wake sleepers whose sleep expired. Ascending tid scan, so tasks
         * expiring on the same tick order by smaller tid. */
        for (int j = 0; j < SCHED_MAX_TASKS; j++) {
            if (slot_is(j, SCHED_SLEEPING) && g_tasks[j].wake_tick <= g_tick) {
                g_tasks[j].state     = SCHED_READY;
                g_tasks[j].wake_tick = 0;
                g_tasks[j].ready_seq = g_seq++;
            }
        }

        int sel = select_ready();
        advanced++;

        if (sel >= 0) {
            g_current = sel + 1;
            g_tasks[sel].fn(g_tasks[sel].arg);
            g_current = SCHED_TID_NONE;

            /* A task still READY on return goes back to the tail of the
             * ready queue. */
            if (g_tasks[sel].state == SCHED_READY)
                g_tasks[sel].ready_seq = g_seq++;
        }
    }

    return advanced;
}
