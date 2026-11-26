#include "scheduler.h"

/*
 * Deterministic priority scheduler, driven by explicit scheduling ticks.
 *
 * All bookkeeping lives in the fixed task table and in the statics below:
 * no system allocator, no threads, no signals, no atomics.
 *
 * Selection rule (per scheduler.h):
 *   - the READY task with the highest priority is selected first;
 *   - among tasks of equal priority the one that has been READY the
 *     longest is selected first (tracked as the tick at which the task
 *     last became READY);
 *   - remaining ties are broken by the lower task id.
 */

#define TID_FIRST 1 /* smallest valid task id */

struct task_slot {
    int state;           /* SCHED_UNUSED / SCHED_READY / SCHED_SLEEPING / SCHED_ZOMBIE */
    sched_task_fn fn;
    void *arg;
    int prio;
    long long ready_stamp; /* tick at which the task last became READY */
    long long wake_tick;   /* first tick at which a sleeping task is READY again */
};

static struct task_slot slots[SCHED_MAX_TASKS];
static long long tick;              /* last scheduling tick processed (0 = none yet) */
static int current;                 /* tid being invoked, or SCHED_TID_NONE */

void sched_init(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        slots[i].state = SCHED_UNUSED;
        slots[i].fn = NULL;
        slots[i].arg = NULL;
        slots[i].prio = SCHED_PRIO_MIN;
        slots[i].ready_stamp = 0;
        slots[i].wake_tick = 0;
    }
    tick = 0;
    current = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    int i;
    if (fn == NULL) return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN) priority = SCHED_PRIO_MIN;
    if (priority > SCHED_PRIO_MAX) priority = SCHED_PRIO_MAX;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        int tid = i + 1;
        /* Never recycle the slot of the task currently being invoked. */
        if (tid == current) continue;
        if (slots[i].state == SCHED_UNUSED || slots[i].state == SCHED_ZOMBIE) {
            slots[i].state = SCHED_READY;
            slots[i].fn = fn;
            slots[i].arg = arg;
            slots[i].prio = priority;
            slots[i].ready_stamp = tick; /* becomes READY now, between ticks */
            slots[i].wake_tick = 0;
            return tid;
        }
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid) {
    if (tid < TID_FIRST || tid > SCHED_MAX_TASKS) return SCHED_UNUSED;
    return slots[tid - 1].state;
}

int sched_current(void) {
    return current;
}

int sched_sleep(unsigned ticks) {
    int idx;
    if (current == SCHED_TID_NONE) return -1;
    idx = current - 1;
    /* A task that already exited cannot be suspended. */
    if (slots[idx].state == SCHED_ZOMBIE) return -1;
    slots[idx].state = SCHED_SLEEPING;
    /* Suspend for the next `ticks` ticks: sleeps through ticks T+1..T+n. */
    slots[idx].wake_tick = tick + (long long)ticks + 1;
    return 0;
}

int sched_wake(int tid) {
    int idx;
    if (tid < TID_FIRST || tid > SCHED_MAX_TASKS) return 0;
    idx = tid - 1;
    if (slots[idx].state != SCHED_SLEEPING) return 0;
    slots[idx].state = SCHED_READY;
    slots[idx].ready_stamp = tick;
    return 1;
}

void sched_exit(void) {
    if (current == SCHED_TID_NONE) return;
    slots[current - 1].state = SCHED_ZOMBIE;
}

int sched_run(int max_ticks) {
    int advanced = 0;
    if (max_ticks < 0) return -1;
    while (advanced < max_ticks) {
        int live = 0;
        int i;
        /* Nothing left to do once no task is READY or SLEEPING. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (slots[i].state == SCHED_READY || slots[i].state == SCHED_SLEEPING) {
                live = 1;
                break;
            }
        }
        if (!live) break;

        tick++;
        advanced++;

        /* Wake sleepers whose sleep has expired. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (slots[i].state == SCHED_SLEEPING && slots[i].wake_tick <= tick) {
                slots[i].state = SCHED_READY;
                slots[i].ready_stamp = tick;
            }
        }

        /* Select: highest priority, longest READY, lowest tid. */
        {
            int best = -1;
            for (i = 0; i < SCHED_MAX_TASKS; i++) {
                if (slots[i].state != SCHED_READY) continue;
                if (best == -1) {
                    best = i;
                    continue;
                }
                if (slots[i].prio > slots[best].prio) {
                    best = i;
                } else if (slots[i].prio == slots[best].prio) {
                    if (slots[i].ready_stamp < slots[best].ready_stamp) {
                        best = i;
                    } else if (slots[i].ready_stamp == slots[best].ready_stamp
                               && i < best) {
                        best = i;
                    }
                }
            }
            if (best != -1) {
                current = best + 1;
                slots[best].fn(slots[best].arg);
                current = SCHED_TID_NONE;
                /* A task that simply returned stays READY and joins the
                 * back of its priority's ready queue. */
                if (slots[best].state == SCHED_READY) {
                    slots[best].ready_stamp = tick;
                }
            }
        }
    }
    return advanced;
}
