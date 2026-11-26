/*
 * Deterministic priority scheduler.
 *
 * Model (see scheduler.h):
 *   - A fixed table of SCHED_MAX_TASKS slots owns every piece of bookkeeping.
 *   - One tick increments the clock by one and invokes exactly one READY task
 *     once (if anything is READY).
 *   - Selection key: highest priority, then the task that has been READY the
 *     longest (monotonic ready stamp), then the lower task id.
 *
 * No allocator, no threads, no signals, no atomics, no file system.
 */

#include "scheduler.h"

typedef struct {
    int              state;      /* SCHED_UNUSED / READY / SLEEPING / ZOMBIE */
    int              tid;        /* task id owned by this slot (valid if used) */
    int              priority;   /* clamped to [SCHED_PRIO_MIN, SCHED_PRIO_MAX] */
    sched_task_fn    fn;
    void            *arg;
    long             ready_seq;  /* ready-order stamp; smaller == ready longer */
    long             wake_tick;  /* first tick at which a sleeper is READY again */
} task_slot;

static task_slot tasks[SCHED_MAX_TASKS];

static long clock_tick;      /* number of ticks completed so far */
static long ready_counter;   /* monotonic stamp source for ready ordering */
static int  current_tid;     /* task being invoked, or SCHED_TID_NONE */
static int  next_tid;        /* next task id to hand out (starts at 1) */

/* ---- helpers ---------------------------------------------------------- */

static int slot_of_tid(int tid) {
    int i;
    if (tid <= 0) return -1;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (tasks[i].state != SCHED_UNUSED && tasks[i].tid == tid) return i;
    }
    return -1;
}

static task_slot *find_slot(int tid) {
    int i = slot_of_tid(tid);
    return (i < 0) ? NULL : &tasks[i];
}

static void make_ready(task_slot *t) {
    t->state = SCHED_READY;
    t->ready_seq = ++ready_counter;
}

/* Any task that could still be invoked without outside help? */
static int has_pending_work(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (tasks[i].state == SCHED_READY || tasks[i].state == SCHED_SLEEPING) return 1;
    }
    return 0;
}

/* Wake every sleeper whose deadline has been reached. */
static void expire_sleepers(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (tasks[i].state == SCHED_SLEEPING && tasks[i].wake_tick <= clock_tick) {
            make_ready(&tasks[i]);
        }
    }
}

/* Pick the READY task with the best selection key, or NULL. */
static task_slot *pick_next(void) {
    task_slot *best = NULL;
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        task_slot *t = &tasks[i];
        if (t->state != SCHED_READY) continue;
        if (best == NULL) { best = t; continue; }
        if (t->priority != best->priority) {
            if (t->priority > best->priority) best = t;
        } else if (t->ready_seq != best->ready_seq) {
            if (t->ready_seq < best->ready_seq) best = t;
        } else if (t->tid < best->tid) {
            best = t;
        }
    }
    return best;
}

static void run_one_tick(void) {
    task_slot *t;
    sched_task_fn fn;
    void *arg;
    int tid;

    clock_tick++;
    expire_sleepers();

    t = pick_next();
    if (t == NULL) return;

    fn  = t->fn;
    arg = t->arg;
    tid = t->tid;

    current_tid = tid;
    fn(arg);
    current_tid = SCHED_TID_NONE;

    /* A task that simply returned stays READY but goes to the back of the
     * ready order so equal priorities share the CPU round-robin style. */
    t = find_slot(tid);
    if (t != NULL && t->state == SCHED_READY) {
        t->ready_seq = ++ready_counter;
    }
}

/* ---- public API ------------------------------------------------------- */

void sched_init(void) {
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        tasks[i].state     = SCHED_UNUSED;
        tasks[i].tid       = 0;
        tasks[i].priority  = SCHED_PRIO_MIN;
        tasks[i].fn        = NULL;
        tasks[i].arg       = NULL;
        tasks[i].ready_seq = 0;
        tasks[i].wake_tick = 0;
    }
    clock_tick    = 0;
    ready_counter = 0;
    current_tid   = SCHED_TID_NONE;
    next_tid      = 1;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    int i, slot = -1;

    if (fn == NULL) return SCHED_TID_NONE;

    /* Reuse a free slot, or a zombie slot whose task has finished for good. */
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (tasks[i].state == SCHED_UNUSED || tasks[i].state == SCHED_ZOMBIE) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return SCHED_TID_NONE;

    if (priority < SCHED_PRIO_MIN) priority = SCHED_PRIO_MIN;
    if (priority > SCHED_PRIO_MAX) priority = SCHED_PRIO_MAX;

    if (next_tid <= 0) next_tid = 1; /* keep ids positive across overflow */

    tasks[slot].tid       = next_tid++;
    tasks[slot].priority  = priority;
    tasks[slot].fn        = fn;
    tasks[slot].arg       = arg;
    tasks[slot].wake_tick = 0;
    make_ready(&tasks[slot]);

    return tasks[slot].tid;
}

int sched_state(int tid) {
    task_slot *t = find_slot(tid);
    return (t == NULL) ? SCHED_UNUSED : t->state;
}

int sched_current(void) {
    return current_tid;
}

int sched_sleep(unsigned ticks) {
    task_slot *t;

    if (current_tid == SCHED_TID_NONE) return -1;
    t = find_slot(current_tid);
    if (t == NULL || t->state != SCHED_READY) return -1;

    /* Skip the next `ticks` ticks; READY again on the tick after that. */
    t->state     = SCHED_SLEEPING;
    t->wake_tick = clock_tick + (long)ticks + 1;
    return 0;
}

int sched_wake(int tid) {
    task_slot *t = find_slot(tid);

    if (t == NULL || t->state != SCHED_SLEEPING) return 0;
    make_ready(t);
    return 1;
}

void sched_exit(void) {
    task_slot *t;

    if (current_tid == SCHED_TID_NONE) return;
    t = find_slot(current_tid);
    if (t == NULL) return;
    t->state = SCHED_ZOMBIE;
}

int sched_run(int max_ticks) {
    int done = 0;

    if (max_ticks < 0) return -1;

    while (done < max_ticks && has_pending_work()) {
        run_one_tick();
        done++;
    }
    return done;
}
