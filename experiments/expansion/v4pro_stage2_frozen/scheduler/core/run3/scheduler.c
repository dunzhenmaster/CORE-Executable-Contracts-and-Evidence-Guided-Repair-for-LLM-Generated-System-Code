#include "scheduler.h"

/*
 * Mini deterministic priority scheduler (T2).
 *
 * Contract (contract.md, the authoritative spec):
 *  - Single-threaded; the caller drives time with sched_run(max_ticks).
 *  - One tick advances the clock by one; if any task is READY, exactly one
 *    READY task function is invoked during that tick, otherwise only the
 *    clock advances.
 *  - Selection: highest priority first; among equal priorities the one that
 *    became READY earliest (FIFO); remaining ties broken by lower tid.
 *    A task that returns while still READY is re-queued at the tail.
 *  - sched_sleep(n) called at tick k: task is not invoked in ticks k+1..k+n,
 *    eligible again from tick k+n+1. n == 0 skips no tick. Any unsigned n is
 *    safe from wraparound into "immediately ready".
 *  - All bookkeeping lives in a fixed table plus module statics: no system
 *    allocator, no threads, no signals, no atomics.
 */

typedef struct {
    sched_task_fn fn;
    void *arg;
    int prio;
    int state;                    /* SCHED_UNUSED/READY/SLEEPING/ZOMBIE */
    unsigned long long ready_seq; /* order in which it became READY */
    unsigned long long wake_tick; /* first tick at which a sleeper is READY */
} sched_task_t;

static sched_task_t g_tasks[SCHED_MAX_TASKS];
static unsigned long long g_seq;   /* monotonic "became READY" stamp */
static unsigned long long g_clock; /* ticks numbered 1, 2, 3, ... */
static int g_current;              /* tid being invoked, or SCHED_TID_NONE */

void sched_init(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        g_tasks[i].fn = NULL;
        g_tasks[i].arg = NULL;
        g_tasks[i].prio = 0;
        g_tasks[i].state = SCHED_UNUSED;
        g_tasks[i].ready_seq = 0;
        g_tasks[i].wake_tick = 0;
    }
    g_seq = 0;
    g_clock = 0;
    g_current = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    int i;
    if (fn == NULL) return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX)
        return SCHED_TID_NONE;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_UNUSED ||
            g_tasks[i].state == SCHED_ZOMBIE)
            break;
    }
    if (i == SCHED_MAX_TASKS) return SCHED_TID_NONE; /* table full */
    g_tasks[i].fn = fn;
    g_tasks[i].arg = arg;
    g_tasks[i].prio = priority;
    g_tasks[i].state = SCHED_READY;
    g_tasks[i].ready_seq = ++g_seq;
    g_tasks[i].wake_tick = 0;
    return i + 1;
}

int sched_state(int tid) {
    if (tid < 1 || tid > SCHED_MAX_TASKS) return SCHED_UNUSED;
    return g_tasks[tid - 1].state;
}

int sched_current(void) {
    return g_current;
}

int sched_sleep(unsigned ticks) {
    unsigned long long w;
    int i;
    if (g_current == SCHED_TID_NONE) return -1;
    i = g_current - 1;
    if (g_tasks[i].state == SCHED_ZOMBIE) return 0; /* already dead: stay dead */
    if (ticks == 0) return 0; /* skip no tick: task stays READY */
    g_tasks[i].state = SCHED_SLEEPING;
    w = g_clock + 1 + (unsigned long long)ticks;
    if (w < g_clock) w = ~0ULL; /* saturate: never wrap to "immediately ready" */
    g_tasks[i].wake_tick = w;
    return 0;
}

int sched_wake(int tid) {
    int i;
    if (tid < 1 || tid > SCHED_MAX_TASKS) return 0;
    i = tid - 1;
    if (g_tasks[i].state != SCHED_SLEEPING) return 0; /* no state change */
    g_tasks[i].state = SCHED_READY;
    g_tasks[i].ready_seq = ++g_seq;
    g_tasks[i].wake_tick = 0;
    return 1;
}

void sched_exit(void) {
    int i;
    if (g_current == SCHED_TID_NONE) return; /* outside a task: no effect */
    i = g_current - 1;
    g_tasks[i].state = SCHED_ZOMBIE; /* never selected again */
    g_tasks[i].wake_tick = 0;
}

int sched_run(int max_ticks) {
    int advanced = 0;
    int i;
    if (max_ticks < 0) return -1;
    while (advanced < max_ticks) {
        int any_live = 0;
        int best = -1;
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (g_tasks[i].state == SCHED_READY ||
                g_tasks[i].state == SCHED_SLEEPING) {
                any_live = 1;
                break;
            }
        }
        if (!any_live) break; /* no READY and no SLEEPING: stop early */

        g_clock++; /* this tick is g_clock */

        /* expired sleepers become READY at the start of this tick */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (g_tasks[i].state == SCHED_SLEEPING &&
                g_tasks[i].wake_tick <= g_clock) {
                g_tasks[i].state = SCHED_READY;
                g_tasks[i].ready_seq = ++g_seq;
                g_tasks[i].wake_tick = 0;
            }
        }

        /* select: highest priority, earliest ready_seq, then lowest tid */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (g_tasks[i].state != SCHED_READY) continue;
            if (best < 0) {
                best = i;
            } else if (g_tasks[i].prio > g_tasks[best].prio) {
                best = i;
            } else if (g_tasks[i].prio == g_tasks[best].prio) {
                if (g_tasks[i].ready_seq < g_tasks[best].ready_seq) {
                    best = i;
                } else if (g_tasks[i].ready_seq == g_tasks[best].ready_seq &&
                           i < best) {
                    best = i;
                }
            }
        }

        if (best >= 0) { /* a READY task exists: invoke exactly one */
            g_current = best + 1;
            g_tasks[best].fn(g_tasks[best].arg);
            g_current = SCHED_TID_NONE;
            if (g_tasks[best].state == SCHED_READY) {
                /* returned while still READY: re-queue at the tail */
                g_tasks[best].ready_seq = ++g_seq;
            }
        }
        advanced++;
    }
    return advanced;
}
