#include "scheduler.h"

#include <limits.h>
#include <stddef.h>

/*
 * Deterministic priority scheduler.
 *
 * Model:
 *   - The clock counts ticks 1, 2, 3, ...
 *   - During a tick, the clock advances, expired sleeps become READY, and at
 *     most one READY task is invoked exactly once.
 *   - Selection order: highest priority, then the task that has been READY the
 *     longest (smallest "ready stamp"), then the lowest task id.
 *   - A task that returns without sleeping/exiting stays READY but is moved to
 *     the back of its priority queue, which yields round-robin between peers.
 *   - EXIT / ZOMBIE tasks are never selectable again.
 *
 * All bookkeeping lives in a fixed table; no allocation, no threads.
 */

typedef struct {
    sched_task_fn fn;
    void *arg;
    int state;                    /* SCHED_UNUSED / READY / SLEEPING / ZOMBIE */
    int prio;                     /* clamped to [SCHED_PRIO_MIN, SCHED_PRIO_MAX] */
    unsigned long long ready_seq; /* stamp taken when the task became READY    */
    unsigned long long wake_tick; /* first tick at which a sleeper is READY   */
} task_slot;

static task_slot g_tasks[SCHED_MAX_TASKS];
static unsigned long long g_clock; /* number of ticks advanced so far */
static unsigned long long g_seq;   /* monotonically increasing ready stamp */
static int g_current;              /* slot id-1 of the running task, or -1 */
static int g_running;              /* re-entrancy guard for sched_run() */

static task_slot *slot_by_id(int tid) {
    if (tid < 1 || tid > SCHED_MAX_TASKS) return NULL;
    task_slot *t = &g_tasks[tid - 1];
    if (t->state == SCHED_UNUSED) return NULL;
    return t;
}

static int any_pending(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_READY ||
            g_tasks[i].state == SCHED_SLEEPING) {
            return 1;
        }
    }
    return 0;
}

static void wake_expired(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        task_slot *t = &g_tasks[i];
        if (t->state == SCHED_SLEEPING && t->wake_tick <= g_clock) {
            t->state = SCHED_READY;
            t->ready_seq = ++g_seq;
        }
    }
}

static int pick_ready(void) {
    int best = -1;
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        task_slot *t = &g_tasks[i];
        if (t->state != SCHED_READY) continue;
        if (best < 0) {
            best = i;
            continue;
        }
        task_slot *b = &g_tasks[best];
        if (t->prio > b->prio ||
            (t->prio == b->prio && t->ready_seq < b->ready_seq)) {
            best = i;
        }
        /* Equal priority and equal stamp: keep the lower id (already `best`,
         * because the scan visits slots in ascending id order). */
    }
    return best;
}

void sched_init(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        g_tasks[i].fn = NULL;
        g_tasks[i].arg = NULL;
        g_tasks[i].state = SCHED_UNUSED;
        g_tasks[i].prio = SCHED_PRIO_MIN;
        g_tasks[i].ready_seq = 0;
        g_tasks[i].wake_tick = 0;
    }
    g_clock = 0;
    g_seq = 0;
    g_current = -1;
    g_running = 0;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    int i;
    int prio;

    if (fn == NULL) return SCHED_TID_NONE;

    prio = priority;
    if (prio < SCHED_PRIO_MIN) prio = SCHED_PRIO_MIN;
    if (prio > SCHED_PRIO_MAX) prio = SCHED_PRIO_MAX;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        task_slot *t = &g_tasks[i];
        if (t->state != SCHED_UNUSED) continue;
        t->fn = fn;
        t->arg = arg;
        t->state = SCHED_READY;
        t->prio = prio;
        t->ready_seq = ++g_seq;
        t->wake_tick = 0;
        return i + 1;
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid) {
    task_slot *t = slot_by_id(tid);
    if (t == NULL) return SCHED_UNUSED;
    return t->state;
}

int sched_current(void) {
    return g_current;
}

int sched_sleep(unsigned ticks) {
    task_slot *t;
    unsigned long long wake;

    if (g_current < 0) return -1;
    t = &g_tasks[g_current];
    if (t->state == SCHED_ZOMBIE) return 0; /* already terminated: no effect */

    if (ticks == 0) {
        /* No suspension requested: stay READY, yield to ready peers. */
        t->state = SCHED_READY;
        t->ready_seq = ++g_seq;
        return 0;
    }

    wake = g_clock + (unsigned long long)ticks + 1ULL;
    if (wake < g_clock) wake = ULLONG_MAX; /* saturate on overflow */
    t->state = SCHED_SLEEPING;
    t->wake_tick = wake;
    return 0;
}

int sched_wake(int tid) {
    task_slot *t = slot_by_id(tid);
    if (t == NULL || t->state != SCHED_SLEEPING) return 0;
    t->state = SCHED_READY;
    t->ready_seq = ++g_seq;
    return 1;
}

void sched_exit(void) {
    if (g_current < 0) return;
    g_tasks[g_current].state = SCHED_ZOMBIE;
}

int sched_run(int max_ticks) {
    int ran = 0;

    if (max_ticks < 0) return -1;
    if (g_running) return 0; /* ticks cannot be nested */

    g_running = 1;
    while (ran < max_ticks) {
        int idx;
        task_slot *t;

        /* Nothing can ever run or wake again: stop early. */
        if (!any_pending()) break;

        g_clock++;
        wake_expired();

        idx = pick_ready();
        if (idx >= 0) {
            int prev = g_current;
            t = &g_tasks[idx];
            g_current = idx;
            t->fn(t->arg);
            g_current = prev;

            /* If the step simply returned, it stays READY but goes to the
             * back of its priority queue. Exit/sleep changed the state. */
            if (t->state == SCHED_READY) {
                t->ready_seq = ++g_seq;
            }
        }

        ran++;
    }
    g_running = 0;
    return ran;
}
