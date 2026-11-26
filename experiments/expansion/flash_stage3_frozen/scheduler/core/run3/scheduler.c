#include <stddef.h>

#include "scheduler.h"

/*
 * Deterministic single-threaded priority scheduler.
 *
 * All bookkeeping lives in the fixed task table plus module statics; no
 * allocation, threads, signals, or filesystem access is used.
 *
 * Time is a monotonically increasing 64-bit tick counter so that an
 * arbitrarily large sleep request (unsigned) can never wrap into an
 * "immediately ready" wake time.
 */

struct sched_task {
    sched_task_fn      fn;
    void              *arg;
    int                state;      /* SCHED_UNUSED / READY / SLEEPING / ZOMBIE */
    int                prio;
    unsigned long long wake_tick;  /* valid while SLEEPING */
    unsigned long long ready_seq;  /* ordering key while READY */
};

static struct sched_task g_tasks[SCHED_MAX_TASKS];
static unsigned long long g_clock;       /* ticks elapsed so far */
static unsigned long long g_seq;         /* monotonically increasing READY order */
static int g_current;                    /* tid of running task, or SCHED_TID_NONE */

static int tid_valid(int tid) {
    return tid >= 1 && tid <= SCHED_MAX_TASKS;
}

static int slot_of(int tid) {
    return tid - 1;
}

static void make_ready(int slot) {
    g_tasks[slot].state = SCHED_READY;
    g_tasks[slot].ready_seq = ++g_seq;
}

static int any_ready(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_READY) return 1;
    }
    return 0;
}

static int any_sleeping(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_SLEEPING) return 1;
    }
    return 0;
}

/* Highest priority, then earliest READY order, then lowest tid. */
static int pick_next(void) {
    int best = -1;
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state != SCHED_READY) continue;
        if (best < 0) {
            best = i;
            continue;
        }
        if (g_tasks[i].prio > g_tasks[best].prio) {
            best = i;
        } else if (g_tasks[i].prio == g_tasks[best].prio &&
                   g_tasks[i].ready_seq < g_tasks[best].ready_seq) {
            best = i;
        }
        /* Equal sequence is impossible; equal prio+seq falls through to the
         * lower tid, which is the earliest slot encountered. */
    }
    return best;
}

void sched_init(void) {
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        g_tasks[i].fn = NULL;
        g_tasks[i].arg = NULL;
        g_tasks[i].state = SCHED_UNUSED;
        g_tasks[i].prio = 0;
        g_tasks[i].wake_tick = 0;
        g_tasks[i].ready_seq = 0;
    }
    g_clock = 0;
    g_seq = 0;
    g_current = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    int i;

    if (fn == NULL) return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX) return SCHED_TID_NONE;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        /* Slots that were never used and slots of exited (ZOMBIE) tasks may
         * both be recycled; only live tasks occupy the table. */
        if (g_tasks[i].state == SCHED_UNUSED ||
            g_tasks[i].state == SCHED_ZOMBIE) {
            g_tasks[i].fn = fn;
            g_tasks[i].arg = arg;
            g_tasks[i].prio = priority;
            g_tasks[i].wake_tick = 0;
            make_ready(i);
            return i + 1;
        }
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid) {
    if (!tid_valid(tid)) return SCHED_UNUSED;
    return g_tasks[slot_of(tid)].state;
}

int sched_current(void) {
    return g_current;
}

int sched_sleep(unsigned ticks) {
    int slot;

    if (g_current == SCHED_TID_NONE) return -1;
    slot = slot_of(g_current);
    if (g_tasks[slot].state != SCHED_READY) return -1;

    g_tasks[slot].state = SCHED_SLEEPING;
    g_tasks[slot].wake_tick = g_clock + (unsigned long long)ticks + 1ULL;
    return 0;
}

int sched_wake(int tid) {
    if (!tid_valid(tid)) return 0;
    if (g_tasks[slot_of(tid)].state != SCHED_SLEEPING) return 0;

    make_ready(slot_of(tid));
    return 1;
}

void sched_exit(void) {
    if (g_current == SCHED_TID_NONE) return;
    g_tasks[slot_of(g_current)].state = SCHED_ZOMBIE;
}

int sched_run(int max_ticks) {
    int advanced = 0;

    if (max_ticks < 0) return -1;

    while (advanced < max_ticks) {
        int i;
        int sel;

        if (!any_ready() && !any_sleeping()) break;

        g_clock++;

        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (g_tasks[i].state == SCHED_SLEEPING &&
                g_tasks[i].wake_tick <= g_clock) {
                make_ready(i);
            }
        }

        sel = pick_next();
        if (sel >= 0) {
            sched_task_fn fn = g_tasks[sel].fn;
            void *arg = g_tasks[sel].arg;

            g_current = sel + 1;
            fn(arg);
            g_current = SCHED_TID_NONE;

            /* Still READY when it returned: move it to the back of its
             * priority queue. */
            if (g_tasks[sel].state == SCHED_READY) {
                g_tasks[sel].ready_seq = ++g_seq;
            }
        }

        advanced++;
    }

    return advanced;
}
