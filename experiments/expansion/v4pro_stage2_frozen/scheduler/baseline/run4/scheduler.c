/*
 * scheduler.c -- small deterministic priority scheduler.
 *
 * Single-threaded, no dynamic allocation: every task lives in a fixed table
 * of SCHED_MAX_TASKS slots, and all bookkeeping is held in that table plus a
 * handful of statics owned by this module.
 */
#include "scheduler.h"

typedef struct {
    sched_task_fn fn;         /* task step, NULL while the slot is unused */
    void        *arg;         /* argument passed to fn */
    int          priority;    /* clamped to [SCHED_PRIO_MIN, SCHED_PRIO_MAX] */
    int          state;       /* SCHED_UNUSED / READY / SLEEPING / ZOMBIE */
    long         ready_since; /* tick at which the task most recently became READY */
    long         sleep_until; /* first tick at which a sleeping task may run again */
} sched_slot_t;

static sched_slot_t sched_slots[SCHED_MAX_TASKS];
static long sched_tick;               /* number of ticks advanced so far */
static int  sched_cur = SCHED_TID_NONE; /* tid being invoked, or NONE outside */

/* Slot index for a tid, or -1 when the tid is out of range. */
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
        sched_slots[i].fn = NULL;
        sched_slots[i].arg = NULL;
        sched_slots[i].priority = SCHED_PRIO_MIN;
        sched_slots[i].state = SCHED_UNUSED;
        sched_slots[i].ready_since = 0;
        sched_slots[i].sleep_until = 0;
    }
    sched_tick = 0;
    sched_cur = SCHED_TID_NONE;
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
        if (sched_slots[i].state == SCHED_UNUSED) {
            sched_slots[i].fn = fn;
            sched_slots[i].arg = arg;
            sched_slots[i].priority = priority;
            sched_slots[i].state = SCHED_READY;
            sched_slots[i].ready_since = sched_tick;
            sched_slots[i].sleep_until = 0;
            return i + 1;
        }
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid)
{
    int i = slot_of(tid);

    if (i < 0)
        return SCHED_UNUSED;
    return sched_slots[i].state;
}

int sched_current(void)
{
    return sched_cur;
}

int sched_sleep(unsigned ticks)
{
    int i;

    if (sched_cur == SCHED_TID_NONE)
        return -1;
    if (ticks == 0)
        return 0; /* sleeping for zero ticks: stay READY */
    i = sched_cur - 1;
    sched_slots[i].state = SCHED_SLEEPING;
    /* Miss exactly the next `ticks` ticks: sleep_until = tick + ticks + 1,
     * so the task wakes on tick+ticks+1 and is selectable there. */
    sched_slots[i].sleep_until = sched_tick + (long)ticks + 1;
    return 0;
}

int sched_wake(int tid)
{
    int i = slot_of(tid);

    if (i < 0)
        return 0;
    if (sched_slots[i].state != SCHED_SLEEPING)
        return 0;
    sched_slots[i].state = SCHED_READY;
    sched_slots[i].ready_since = sched_tick;
    return 1;
}

void sched_exit(void)
{
    if (sched_cur == SCHED_TID_NONE)
        return; /* no calling task: nothing to terminate */
    sched_slots[sched_cur - 1].state = SCHED_ZOMBIE;
}

/* Pick the READY task to run: highest priority, then longest READY,
 * then lowest tid (the ascending scan keeps the lowest tid on ties). */
static int sched_select(void)
{
    int i;
    int best = SCHED_TID_NONE;
    int best_prio = SCHED_PRIO_MIN - 1;
    long best_ready = 0;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (sched_slots[i].state != SCHED_READY)
            continue;
        if (best == SCHED_TID_NONE ||
            sched_slots[i].priority > best_prio ||
            (sched_slots[i].priority == best_prio &&
             sched_slots[i].ready_since < best_ready)) {
            best = i + 1;
            best_prio = sched_slots[i].priority;
            best_ready = sched_slots[i].ready_since;
        }
    }
    return best;
}

int sched_run(int max_ticks)
{
    int advanced = 0;
    int i;
    int tid;

    if (max_ticks < 0)
        return -1;

    while (advanced < max_ticks) {
        int any_live = 0;

        /* Nothing READY or SLEEPING means nothing can ever run again:
         * stop early instead of idling forever. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (sched_slots[i].state == SCHED_READY ||
                sched_slots[i].state == SCHED_SLEEPING) {
                any_live = 1;
                break;
            }
        }
        if (!any_live)
            break;

        sched_tick++;

        /* Expired sleepers become READY for this tick. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (sched_slots[i].state == SCHED_SLEEPING &&
                sched_tick >= sched_slots[i].sleep_until) {
                sched_slots[i].state = SCHED_READY;
                sched_slots[i].ready_since = sched_tick;
            }
        }

        tid = sched_select();
        if (tid != SCHED_TID_NONE) {
            sched_task_fn fn = sched_slots[tid - 1].fn;
            void *arg = sched_slots[tid - 1].arg;

            sched_cur = tid;
            fn(arg);
            sched_cur = SCHED_TID_NONE;
            /* The task may have slept or exited during fn(); leave its
             * state exactly as the task set it. */
        }
        advanced++;
    }

    return advanced;
}
