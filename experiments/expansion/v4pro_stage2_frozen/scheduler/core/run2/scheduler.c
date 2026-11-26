/*
 * Deterministic priority scheduler, driven by explicit scheduling ticks.
 *
 * Model (per contract):
 *  - No concurrency: the caller advances the clock with sched_run().
 *  - One tick advances the clock by one; during a tick exactly one READY
 *    task's function is invoked once (if any task is READY after sleep
 *    expiry). If no task is READY the tick only advances the clock.
 *  - Selection: highest priority first; among equal priority the task that
 *    became READY earliest (FIFO); remaining ties broken by lowest tid.
 *    A task that returns while still READY is re-queued at the tail.
 *  - sched_sleep(n) called during tick k: not invoked during ticks k+1..k+n,
 *    selectable from tick k+n+1. n == 0 skips no ticks. No unsigned n may
 *    wrap around to "immediately ready".
 *  - All bookkeeping lives in a fixed task table and static state owned by
 *    this module: no system allocator, no threads, no signals.
 */

#include "scheduler.h"

typedef struct {
    sched_task_fn fn;            /* task function (valid when not UNUSED) */
    void *arg;                   /* argument passed to fn */
    int priority;                /* priority when spawned */
    int state;                   /* SCHED_UNUSED/READY/SLEEPING/ZOMBIE */
    unsigned long long wake_tick;/* valid while SLEEPING: ready when clock > wake_tick */
    unsigned long long ready_seq;/* valid while READY: global "became READY" order */
} sched_slot;

/* Fixed task table: slot 0 is never used; valid tids are 1..SCHED_MAX_TASKS. */
static sched_slot g_slots[SCHED_MAX_TASKS + 1];
static unsigned long long g_clock;   /* number of ticks executed so far */
static unsigned long long g_seq;     /* monotonic "became READY" sequence */
static int g_current;                /* tid of task being invoked, or SCHED_TID_NONE */

void sched_init(void)
{
    for (int i = 0; i <= SCHED_MAX_TASKS; i++) {
        g_slots[i].fn = NULL;
        g_slots[i].arg = NULL;
        g_slots[i].priority = 0;
        g_slots[i].state = SCHED_UNUSED;
        g_slots[i].wake_tick = 0;
        g_slots[i].ready_seq = 0;
    }
    g_clock = 0;
    g_seq = 0;
    g_current = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    if (fn == NULL)
        return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX)
        return SCHED_TID_NONE;

    /* Lowest free or ZOMBIE slot (zombie slots are reusable). */
    for (int tid = 1; tid <= SCHED_MAX_TASKS; tid++) {
        if (g_slots[tid].state == SCHED_UNUSED ||
            g_slots[tid].state == SCHED_ZOMBIE) {
            g_slots[tid].fn = fn;
            g_slots[tid].arg = arg;
            g_slots[tid].priority = priority;
            g_slots[tid].state = SCHED_READY;
            g_slots[tid].wake_tick = 0;
            g_slots[tid].ready_seq = g_seq++;
            return tid;
        }
    }
    return SCHED_TID_NONE; /* table full */
}

int sched_state(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return SCHED_UNUSED;
    return g_slots[tid].state;
}

int sched_current(void)
{
    return g_current;
}

int sched_sleep(unsigned ticks)
{
    if (g_current == SCHED_TID_NONE)
        return -1;
    if (ticks == 0)
        return 0; /* no ticks skipped: task stays READY */

    /* Ready from the first tick t with t > g_clock + ticks. */
    unsigned long long wt = g_clock + (unsigned long long)ticks;
    if (wt < g_clock) /* cannot happen in practice; never wrap to "ready now" */
        wt = ~0ULL;
    g_slots[g_current].state = SCHED_SLEEPING;
    g_slots[g_current].wake_tick = wt;
    return 0;
}

int sched_wake(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return 0;
    if (g_slots[tid].state != SCHED_SLEEPING)
        return 0;
    g_slots[tid].state = SCHED_READY;
    g_slots[tid].wake_tick = 0;
    g_slots[tid].ready_seq = g_seq++;
    return 1;
}

void sched_exit(void)
{
    if (g_current == SCHED_TID_NONE)
        return; /* outside a task: no side effect */
    g_slots[g_current].state = SCHED_ZOMBIE;
}

int sched_run(int max_ticks)
{
    if (max_ticks < 0)
        return -1;

    int advanced = 0;
    for (; advanced < max_ticks; advanced++) {
        int has_ready = 0;
        int has_sleeping = 0;
        for (int tid = 1; tid <= SCHED_MAX_TASKS; tid++) {
            if (g_slots[tid].state == SCHED_READY)
                has_ready = 1;
            else if (g_slots[tid].state == SCHED_SLEEPING)
                has_sleeping = 1;
        }
        /* Stop early when neither a READY nor a SLEEPING task exists. */
        if (!has_ready && !has_sleeping)
            break;

        g_clock++; /* this tick is now k+1 = g_clock */

        /* Expire sleeps: ready from the first tick t with wake_tick < t.
         * Expiries get fresh FIFO sequence numbers in ascending tid order,
         * which makes equal-priority "simultaneous" wakeups pick the
         * lowest tid first. */
        for (int tid = 1; tid <= SCHED_MAX_TASKS; tid++) {
            if (g_slots[tid].state == SCHED_SLEEPING &&
                g_slots[tid].wake_tick < g_clock) {
                g_slots[tid].state = SCHED_READY;
                g_slots[tid].wake_tick = 0;
                g_slots[tid].ready_seq = g_seq++;
            }
        }

        /* Select: highest priority, then earliest ready_seq, then lowest tid. */
        int best = SCHED_TID_NONE;
        for (int tid = 1; tid <= SCHED_MAX_TASKS; tid++) {
            if (g_slots[tid].state != SCHED_READY)
                continue;
            if (best == SCHED_TID_NONE ||
                g_slots[tid].priority > g_slots[best].priority ||
                (g_slots[tid].priority == g_slots[best].priority &&
                 (g_slots[tid].ready_seq < g_slots[best].ready_seq ||
                  (g_slots[tid].ready_seq == g_slots[best].ready_seq &&
                   tid < best)))) {
                best = tid;
            }
        }

        if (best != SCHED_TID_NONE) {
            g_current = best;
            g_slots[best].fn(g_slots[best].arg);
            g_current = SCHED_TID_NONE;
            /* A task that returned while still READY re-queues at the tail. */
            if (g_slots[best].state == SCHED_READY)
                g_slots[best].ready_seq = g_seq++;
        }
    }
    return advanced;
}
