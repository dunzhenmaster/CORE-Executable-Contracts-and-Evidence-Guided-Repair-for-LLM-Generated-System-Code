#include "scheduler.h"

/*
 * Mini deterministic priority scheduler.
 *
 * Model (per contract):
 *   - The caller drives the clock with sched_run(); one tick == one clock step.
 *   - Within a tick, at most one READY task function is invoked, exactly once.
 *   - A task that returns while still READY is requeued at the tail of its
 *     priority's FIFO order.
 *
 * All bookkeeping lives in the fixed task table and in statics owned here.
 * No dynamic allocation, no threads, no signals, no atomics.
 */

typedef struct {
    sched_task_fn     fn;
    void             *arg;
    int               state;     /* SCHED_UNUSED / READY / SLEEPING / ZOMBIE */
    int               prio;
    unsigned long long seq;      /* "became READY" ordering stamp, smaller == earlier */
    unsigned long long wake_tick;/* last tick the task must stay unselected */
} sched_task;

static sched_task        tasks[SCHED_MAX_TASKS];
static unsigned long long clock_tick;   /* current tick number, starts at 0 */
static unsigned long long seq_counter;  /* monotonically increasing */
static int                current_tid;  /* 0 when outside a task */

static int tid_valid(int tid) {
    return tid >= 1 && tid <= SCHED_MAX_TASKS;
}

static int slot_of(int tid) {
    return tid - 1;
}

void sched_init(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; ++i) {
        tasks[i].fn = NULL;
        tasks[i].arg = NULL;
        tasks[i].state = SCHED_UNUSED;
        tasks[i].prio = 0;
        tasks[i].seq = 0;
        tasks[i].wake_tick = 0;
    }
    clock_tick = 0;
    seq_counter = 0;
    current_tid = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    int i;
    int slot = -1;

    if (fn == NULL) return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX) return SCHED_TID_NONE;

    /* Lowest free slot: unused, or a zombie slot that may be reused. */
    for (i = 0; i < SCHED_MAX_TASKS; ++i) {
        if (tasks[i].state == SCHED_UNUSED || tasks[i].state == SCHED_ZOMBIE) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return SCHED_TID_NONE;

    tasks[slot].fn = fn;
    tasks[slot].arg = arg;
    tasks[slot].prio = priority;
    tasks[slot].state = SCHED_READY;
    tasks[slot].seq = ++seq_counter;
    tasks[slot].wake_tick = 0;

    return slot + 1;
}

int sched_state(int tid) {
    if (!tid_valid(tid)) return SCHED_UNUSED;
    return tasks[slot_of(tid)].state;
}

int sched_current(void) {
    return current_tid;
}

int sched_sleep(unsigned ticks) {
    int idx;

    if (current_tid == SCHED_TID_NONE) return -1;

    idx = slot_of(current_tid);
    tasks[idx].state = SCHED_SLEEPING;
    /*
     * Called during tick k: unselectable for ticks k+1..k+n, selectable from
     * k+n+1 onward.  Store the last forbidden tick as k+n; the waker selects
     * a sleeper when clock > wake_tick.  A 64-bit sum keeps every unsigned n
     * (including UINT_MAX) from wrapping into "ready immediately".
     */
    tasks[idx].wake_tick = clock_tick + (unsigned long long)ticks;
    tasks[idx].seq = 0;
    return 0;
}

int sched_wake(int tid) {
    int idx;

    if (!tid_valid(tid)) return 0;

    idx = slot_of(tid);
    if (tasks[idx].state != SCHED_SLEEPING) return 0;

    tasks[idx].state = SCHED_READY;
    tasks[idx].seq = ++seq_counter;  /* selectable from the next tick onward */
    tasks[idx].wake_tick = 0;
    return 1;
}

void sched_exit(void) {
    if (current_tid == SCHED_TID_NONE) return;
    tasks[slot_of(current_tid)].state = SCHED_ZOMBIE;
}

static void wake_expired(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; ++i) {
        if (tasks[i].state == SCHED_SLEEPING && clock_tick > tasks[i].wake_tick) {
            tasks[i].state = SCHED_READY;
            tasks[i].seq = ++seq_counter;
            tasks[i].wake_tick = 0;
        }
    }
}

static int any_state(int wanted) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; ++i) {
        if (tasks[i].state == wanted) return 1;
    }
    return 0;
}

/* Highest priority, then earliest READY stamp, then lowest tid. */
static int pick_ready(void) {
    int i;
    int best = -1;

    for (i = 0; i < SCHED_MAX_TASKS; ++i) {
        if (tasks[i].state != SCHED_READY) continue;
        if (best < 0) { best = i; continue; }

        if (tasks[i].prio > tasks[best].prio) {
            best = i;
        } else if (tasks[i].prio == tasks[best].prio) {
            if (tasks[i].seq < tasks[best].seq) {
                best = i;
            } else if (tasks[i].seq == tasks[best].seq && i < best) {
                best = i;
            }
        }
    }
    return best;
}

/* Run exactly one tick. */
static void run_one_tick(void) {
    int idx;
    int tid;

    clock_tick++;
    wake_expired();

    idx = pick_ready();
    if (idx < 0) return;  /* nothing READY: the tick only advances the clock */

    tid = idx + 1;
    current_tid = tid;
    tasks[idx].fn(tasks[idx].arg);
    current_tid = SCHED_TID_NONE;

    /* Still READY after being invoked: requeue at the tail of its priority. */
    if (tasks[idx].state == SCHED_READY) {
        tasks[idx].seq = ++seq_counter;
    }
}

int sched_run(int max_ticks) {
    int advanced = 0;

    if (max_ticks < 0) return -1;

    while (advanced < max_ticks) {
        if (!any_state(SCHED_READY) && !any_state(SCHED_SLEEPING)) break;
        run_one_tick();
        advanced++;
    }
    return advanced;
}
