#include "scheduler.h"

#include <limits.h>

/*
 * Deterministic priority scheduler.
 *
 * Bookkeeping lives entirely in this fixed table plus a few statics; there are
 * no allocations, no threads, no signals and no atomics.
 *
 * Selection order for a tick:
 *   1. highest priority first;
 *   2. READY the longest first (FIFO by the tick at which the task became
 *      READY);
 *   3. remaining ties by lower task id.
 *
 * "Ready the longest" is tracked with (ready_tick, ready_pos).  ready_pos is 0
 * for a task that entered READY during a tick's wake-up phase (or between
 * ticks) and 1 for a task that merely returned from its invocation still
 * READY, which puts it at the tail of its priority class as the contract
 * requires.  Only one task is invoked per tick, so at most one such re-queue
 * happens per tick and a two-valued position is enough.
 */

typedef struct {
    sched_task_fn fn;
    void *arg;
    int state;                     /* SCHED_UNUSED / READY / SLEEPING / ZOMBIE */
    int prio;
    long long ready_tick;          /* tick at which the task entered READY    */
    int ready_pos;                 /* 0 = fresh, 1 = re-queued after a step   */
    unsigned long long wake_tick;  /* first tick at which a sleeper may run   */
} sched_slot;

static sched_slot slots[SCHED_MAX_TASKS];
static long long sched_clock;      /* ticks advanced so far, starts at 0      */
static int sched_running_tid;      /* tid currently being invoked, or NONE    */

static int tid_valid(int tid)
{
    return tid >= 1 && tid <= SCHED_MAX_TASKS;
}

static void enter_ready(int idx, long long when, int pos)
{
    slots[idx].state = SCHED_READY;
    slots[idx].ready_tick = when;
    slots[idx].ready_pos = pos;
}

/* True when slot a must be picked before slot b. */
static int slot_before(int a, int b)
{
    if (slots[a].prio != slots[b].prio) {
        return slots[a].prio > slots[b].prio;
    }
    if (slots[a].ready_tick != slots[b].ready_tick) {
        return slots[a].ready_tick < slots[b].ready_tick;
    }
    if (slots[a].ready_pos != slots[b].ready_pos) {
        return slots[a].ready_pos < slots[b].ready_pos;
    }
    return a < b;
}

void sched_init(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        slots[i].fn = NULL;
        slots[i].arg = NULL;
        slots[i].state = SCHED_UNUSED;
        slots[i].prio = 0;
        slots[i].ready_tick = 0;
        slots[i].ready_pos = 0;
        slots[i].wake_tick = 0;
    }
    sched_clock = 0;
    sched_running_tid = SCHED_TID_NONE;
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
        if (slots[i].state == SCHED_UNUSED || slots[i].state == SCHED_ZOMBIE) {
            slots[i].fn = fn;
            slots[i].arg = arg;
            slots[i].prio = priority;
            slots[i].wake_tick = 0;
            enter_ready(i, sched_clock, 0);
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
    return slots[tid - 1].state;
}

int sched_current(void)
{
    return sched_running_tid;
}

int sched_sleep(unsigned ticks)
{
    int idx;
    unsigned long long base;
    unsigned long long n;
    unsigned long long wake;

    if (sched_running_tid == SCHED_TID_NONE) {
        return -1;
    }
    idx = sched_running_tid - 1;

    /*
     * Called during tick k: the task must not run on ticks k+1 .. k+n and is
     * selectable from tick k+n+1.  Saturate instead of wrapping so any
     * unsigned n yields a far-future wake tick, never "ready immediately".
     */
    base = (unsigned long long)sched_clock;
    n = (unsigned long long)ticks;
    if (n >= ULLONG_MAX - base) {
        wake = ULLONG_MAX;
    } else {
        wake = base + n + 1ULL;
    }

    slots[idx].state = SCHED_SLEEPING;
    slots[idx].wake_tick = wake;
    return 0;
}

int sched_wake(int tid)
{
    if (!tid_valid(tid)) {
        return 0;
    }
    if (slots[tid - 1].state != SCHED_SLEEPING) {
        return 0;
    }
    enter_ready(tid - 1, sched_clock, 0);
    return 1;
}

void sched_exit(void)
{
    if (sched_running_tid == SCHED_TID_NONE) {
        return;
    }
    slots[sched_running_tid - 1].state = SCHED_ZOMBIE;
}

int sched_run(int max_ticks)
{
    int advanced = 0;

    if (max_ticks < 0) {
        return -1;
    }

    while (advanced < max_ticks) {
        int i;
        int has_ready = 0;
        int has_sleeping = 0;
        int pick = -1;

        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (slots[i].state == SCHED_READY) {
                has_ready = 1;
            } else if (slots[i].state == SCHED_SLEEPING) {
                has_sleeping = 1;
            }
        }
        if (!has_ready && !has_sleeping) {
            break;
        }

        sched_clock++;
        advanced++;

        /* Wake sleepers in ascending tid order so equal readiness ties fall
         * back to the lower tid. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (slots[i].state == SCHED_SLEEPING &&
                slots[i].wake_tick <= (unsigned long long)sched_clock) {
                enter_ready(i, sched_clock, 0);
            }
        }

        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (slots[i].state != SCHED_READY) {
                continue;
            }
            if (pick < 0 || slot_before(i, pick)) {
                pick = i;
            }
        }

        if (pick >= 0) {
            sched_task_fn fn = slots[pick].fn;
            void *arg = slots[pick].arg;

            sched_running_tid = pick + 1;
            fn(arg);
            sched_running_tid = SCHED_TID_NONE;

            /* Still READY after returning means "plain step": re-queue at the
             * tail of its priority class. */
            if (slots[pick].state == SCHED_READY) {
                slots[pick].ready_tick = sched_clock;
                slots[pick].ready_pos = 1;
            }
        }
    }

    return advanced;
}
