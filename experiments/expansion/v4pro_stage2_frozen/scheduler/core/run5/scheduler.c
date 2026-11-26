#include "scheduler.h"

/*
 * Deterministic priority scheduler driven by explicit scheduling ticks.
 *
 * Model (contract.md):
 *  - No concurrency, no threads. The caller advances the clock with
 *    sched_run(max_ticks), one tick at a time.
 *  - A tick advances the clock by one; if any task is READY, exactly one
 *    READY task's function is invoked once during that tick; otherwise the
 *    clock just advances.
 *  - Selection: highest priority first; among equal priorities the task that
 *    became READY earliest (FIFO); remaining ties broken by smaller tid. A
 *    task that is invoked and returns still READY is re-enqueued at the back.
 *  - sched_sleep(n) called at tick k: the task is not called during ticks
 *    k+1..k+n and is selectable again from tick k+n+1.
 *
 * All bookkeeping lives in a fixed task table plus scheduler-owned statics:
 * no system allocator, no threads, no signals, no atomics.
 */

typedef struct {
    sched_task_fn      fn;
    void              *arg;
    int                priority;
    int                state;      /* SCHED_UNUSED/READY/SLEEPING/ZOMBIE */
    unsigned long long wake_tick;  /* tick from which a sleeper is callable */
    unsigned long long ready_seq;  /* order in which the task became READY */
} slot_t;

static slot_t           g_tasks[SCHED_MAX_TASKS];
static unsigned long long g_clock; /* current tick number (1, 2, 3, ...) */
static unsigned long long g_seq;   /* monotonic "became READY" counter */
static int              g_cur;     /* tid of the task being invoked */

void sched_init(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        g_tasks[i].fn = NULL;
        g_tasks[i].arg = NULL;
        g_tasks[i].priority = SCHED_PRIO_MIN;
        g_tasks[i].state = SCHED_UNUSED;
        g_tasks[i].wake_tick = 0;
        g_tasks[i].ready_seq = 0;
    }
    g_clock = 0;
    g_seq = 0;
    g_cur = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    int i;

    if (fn == NULL)
        return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX)
        return SCHED_TID_NONE;

    /* First UNUSED or ZOMBIE slot; ZOMBIE slots are reusable. */
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_UNUSED ||
            g_tasks[i].state == SCHED_ZOMBIE) {
            g_tasks[i].fn = fn;
            g_tasks[i].arg = arg;
            g_tasks[i].priority = priority;
            g_tasks[i].state = SCHED_READY;
            g_tasks[i].wake_tick = 0;
            g_tasks[i].ready_seq = ++g_seq;
            return i + 1;
        }
    }
    return SCHED_TID_NONE; /* table full */
}

int sched_state(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return SCHED_UNUSED;
    return g_tasks[tid - 1].state;
}

int sched_current(void)
{
    return g_cur;
}

int sched_sleep(unsigned ticks)
{
    int i;

    if (g_cur == SCHED_TID_NONE)
        return -1; /* called outside a task */
    i = g_cur - 1;
    if (g_tasks[i].state == SCHED_ZOMBIE)
        return -1; /* already exited: cannot sleep */
    if (ticks == 0)
        return 0;  /* no ticks skipped: stays READY */

    g_tasks[i].state = SCHED_SLEEPING;
    /* 64-bit arithmetic: no unsigned wrap-around into "ready now". */
    g_tasks[i].wake_tick = g_clock + (unsigned long long)ticks + 1ULL;
    return 0;
}

int sched_wake(int tid)
{
    int i;

    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return 0;
    i = tid - 1;
    if (g_tasks[i].state != SCHED_SLEEPING)
        return 0; /* READY/ZOMBIE/unknown: no state change */

    g_tasks[i].state = SCHED_READY;
    g_tasks[i].wake_tick = 0;
    g_tasks[i].ready_seq = ++g_seq;
    return 1;
}

void sched_exit(void)
{
    int i;

    if (g_cur == SCHED_TID_NONE)
        return; /* outside a task: no side effects */
    i = g_cur - 1;
    g_tasks[i].state = SCHED_ZOMBIE;
    g_tasks[i].wake_tick = 0;
}

int sched_run(int max_ticks)
{
    int advanced = 0;
    int i;

    if (max_ticks < 0)
        return -1;

    while (advanced < max_ticks) {
        int any = 0;
        int best = -1;

        /* Stop early when no task is READY or SLEEPING. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (g_tasks[i].state == SCHED_READY ||
                g_tasks[i].state == SCHED_SLEEPING) {
                any = 1;
                break;
            }
        }
        if (!any)
            break;

        /* One tick: advance the clock. */
        g_clock++;

        /* Expired sleepers become READY (selectable from this tick on). */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (g_tasks[i].state == SCHED_SLEEPING &&
                g_tasks[i].wake_tick <= g_clock) {
                g_tasks[i].state = SCHED_READY;
                g_tasks[i].wake_tick = 0;
                g_tasks[i].ready_seq = ++g_seq;
            }
        }

        /* Select the best READY task: highest priority, earliest ready,
         * smallest tid. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (g_tasks[i].state != SCHED_READY)
                continue;
            if (best < 0) {
                best = i;
                continue;
            }
            if (g_tasks[i].priority > g_tasks[best].priority) {
                best = i;
            } else if (g_tasks[i].priority == g_tasks[best].priority) {
                if (g_tasks[i].ready_seq < g_tasks[best].ready_seq) {
                    best = i;
                } else if (g_tasks[i].ready_seq == g_tasks[best].ready_seq &&
                           i < best) {
                    best = i;
                }
            }
        }

        advanced++;

        if (best >= 0) {
            /* Invoke exactly one READY task during this tick. */
            g_cur = best + 1;
            g_tasks[best].fn(g_tasks[best].arg);
            g_cur = SCHED_TID_NONE;
            /* Returned still READY: re-enqueue at the back of the queue. */
            if (g_tasks[best].state == SCHED_READY)
                g_tasks[best].ready_seq = ++g_seq;
        }
    }

    return advanced;
}
