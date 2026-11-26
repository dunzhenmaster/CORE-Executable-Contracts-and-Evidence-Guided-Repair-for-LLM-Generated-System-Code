/*
 * Deterministic priority scheduler, driven by explicit scheduling ticks.
 *
 * All bookkeeping lives in a fixed table of SCHED_MAX_TASKS slots plus a few
 * statics owned by this module. No system allocator, no threads, no signals,
 * no atomics, no filesystem access.
 */
#include "scheduler.h"

typedef struct sched_slot {
    sched_task_fn fn;
    void        *arg;
    int          prio;
    int          state;       /* SCHED_UNUSED..SCHED_ZOMBIE */
    unsigned long ready_since; /* tick when the task last became READY */
    unsigned long sleep_until; /* tick at which a sleeping task wakes up */
} sched_slot;

static sched_slot sched_tasks[SCHED_MAX_TASKS];
static int sched_cur = SCHED_TID_NONE; /* task being invoked, or NONE */
static unsigned long sched_clock = 0;  /* current tick number */

static int sched_valid_tid(int tid) {
    return tid >= 1 && tid <= SCHED_MAX_TASKS;
}

/* Pick the READY task: highest priority, then longest ready, then lowest tid.
 * Returns slot index (0-based) or -1 if no task is READY. */
static int sched_select(void) {
    int best = -1;
    for (int i = 0; i < SCHED_MAX_TASKS; i++) {
        if (sched_tasks[i].state != SCHED_READY) continue;
        if (best < 0) {
            best = i;
            continue;
        }
        if (sched_tasks[i].prio > sched_tasks[best].prio) {
            best = i;
        } else if (sched_tasks[i].prio == sched_tasks[best].prio &&
                   sched_tasks[i].ready_since < sched_tasks[best].ready_since) {
            best = i;
        }
        /* equal priority and ready time: first seen (lowest tid) stays. */
    }
    return best;
}

void sched_init(void) {
    for (int i = 0; i < SCHED_MAX_TASKS; i++) {
        sched_tasks[i].fn = NULL;
        sched_tasks[i].arg = NULL;
        sched_tasks[i].prio = SCHED_PRIO_MIN;
        sched_tasks[i].state = SCHED_UNUSED;
        sched_tasks[i].ready_since = 0;
        sched_tasks[i].sleep_until = 0;
    }
    sched_cur = SCHED_TID_NONE;
    sched_clock = 0;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    if (fn == NULL) return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN) priority = SCHED_PRIO_MIN;
    if (priority > SCHED_PRIO_MAX) priority = SCHED_PRIO_MAX;
    for (int i = 0; i < SCHED_MAX_TASKS; i++) {
        if (sched_tasks[i].state != SCHED_UNUSED) continue;
        sched_tasks[i].fn = fn;
        sched_tasks[i].arg = arg;
        sched_tasks[i].prio = priority;
        sched_tasks[i].state = SCHED_READY;
        sched_tasks[i].ready_since = sched_clock;
        sched_tasks[i].sleep_until = 0;
        return i + 1;
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid) {
    if (!sched_valid_tid(tid)) return SCHED_UNUSED;
    return sched_tasks[tid - 1].state;
}

int sched_current(void) {
    return sched_cur;
}

int sched_sleep(unsigned ticks) {
    int idx;
    if (sched_cur == SCHED_TID_NONE) return -1;
    idx = sched_cur - 1;
    if (sched_tasks[idx].state != SCHED_READY) return 0;
    sched_tasks[idx].state = SCHED_SLEEPING;
    /* Suspend for the next `ticks` ticks: ready again at clock+ticks+1. */
    sched_tasks[idx].sleep_until = sched_clock + ticks + 1;
    return 0;
}

int sched_wake(int tid) {
    int idx;
    if (!sched_valid_tid(tid)) return 0;
    idx = tid - 1;
    if (sched_tasks[idx].state != SCHED_SLEEPING) return 0;
    sched_tasks[idx].state = SCHED_READY;
    sched_tasks[idx].ready_since = sched_clock;
    sched_tasks[idx].sleep_until = 0;
    return 1;
}

void sched_exit(void) {
    if (sched_cur == SCHED_TID_NONE) return;
    sched_tasks[sched_cur - 1].state = SCHED_ZOMBIE;
}

int sched_run(int max_ticks) {
    int advanced = 0;

    if (max_ticks < 0) return -1;

    for (int t = 0; t < max_ticks; t++) {
        int have_work = 0;
        for (int i = 0; i < SCHED_MAX_TASKS; i++) {
            if (sched_tasks[i].state == SCHED_READY ||
                sched_tasks[i].state == SCHED_SLEEPING) {
                have_work = 1;
                break;
            }
        }
        /* Nothing can ever change again in this call: stop early. */
        if (!have_work) break;

        sched_clock++;
        advanced++;

        /* Wake sleepers whose sleep has expired. */
        for (int i = 0; i < SCHED_MAX_TASKS; i++) {
            if (sched_tasks[i].state == SCHED_SLEEPING &&
                sched_tasks[i].sleep_until <= sched_clock) {
                sched_tasks[i].state = SCHED_READY;
                sched_tasks[i].ready_since = sched_clock;
                sched_tasks[i].sleep_until = 0;
            }
        }

        /* Invoke exactly one READY task, if any. */
        {
            int sel = sched_select();
            if (sel >= 0) {
                sched_cur = sel + 1;
                sched_tasks[sel].fn(sched_tasks[sel].arg);
                sched_cur = SCHED_TID_NONE;
                if (sched_tasks[sel].state == SCHED_READY) {
                    /* Ran and stayed ready: go to the back of the ready queue. */
                    sched_tasks[sel].ready_since = sched_clock;
                }
            }
        }
    }
    return advanced;
}
