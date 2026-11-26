#include "scheduler.h"

/*
 * Small deterministic priority scheduler, driven by explicit ticks.
 *
 * All bookkeeping lives in the fixed task table below and in the module's
 * own statics: no system allocator, no threads, no signals, no atomics.
 *
 * Model (contract.md / scheduler.h):
 *   - one tick advances the clock by one; during a tick exactly one READY
 *     task's function is invoked once (if any task is READY);
 *   - selection: highest priority, then the one READY the longest (FIFO),
 *     then the smaller tid;
 *   - sched_sleep(n) inside tick k: not invoked in ticks k+1..k+n, eligible
 *     again from tick k+n+1;
 *   - a task that returns while still READY goes to the back of the queue.
 */

typedef struct {
    sched_task_fn      fn;
    void              *arg;
    int                state;      /* SCHED_UNUSED / READY / SLEEPING / ZOMBIE */
    int                priority;
    unsigned long long ready_seq;  /* order in which it became READY           */
    unsigned long long wake_tick;  /* tick at which a SLEEPING task wakes      */
} sched_task_t;

/* Slot 0 is never used, so a task id equals its table index. */
static sched_task_t sched_tasks[SCHED_MAX_TASKS + 1];

static unsigned long long sched_clock;   /* ticks advanced so far (1, 2, ...)  */
static unsigned long long sched_seq;     /* monotonic "became READY" sequence  */
static int sched_current_tid;            /* task being invoked, or TID_NONE    */

void sched_init(void)
{
    int i;

    for (i = 0; i <= SCHED_MAX_TASKS; i++) {
        sched_tasks[i].fn = NULL;
        sched_tasks[i].arg = NULL;
        sched_tasks[i].state = SCHED_UNUSED;
        sched_tasks[i].priority = 0;
        sched_tasks[i].ready_seq = 0;
        sched_tasks[i].wake_tick = 0;
    }
    sched_clock = 0;
    sched_seq = 0;
    sched_current_tid = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    int tid;

    if (fn == NULL)
        return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX)
        return SCHED_TID_NONE;

    /* First unused slot, or reuse a ZOMBIE slot. */
    for (tid = 1; tid <= SCHED_MAX_TASKS; tid++) {
        if (sched_tasks[tid].state == SCHED_UNUSED ||
            sched_tasks[tid].state == SCHED_ZOMBIE) {
            sched_tasks[tid].fn = fn;
            sched_tasks[tid].arg = arg;
            sched_tasks[tid].priority = priority;
            sched_tasks[tid].state = SCHED_READY;
            sched_tasks[tid].ready_seq = ++sched_seq;
            sched_tasks[tid].wake_tick = 0;
            return tid;
        }
    }
    return SCHED_TID_NONE;  /* table full of live tasks */
}

int sched_state(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return SCHED_UNUSED;
    return sched_tasks[tid].state;
}

int sched_current(void)
{
    return sched_current_tid;
}

int sched_sleep(unsigned ticks)
{
    if (sched_current_tid == SCHED_TID_NONE)
        return -1;  /* outside a task */
    /* An exited task must never become selectable again. */
    if (sched_tasks[sched_current_tid].state == SCHED_ZOMBIE)
        return 0;
    if (ticks == 0)
        return 0;   /* skips no tick: stays READY */
    sched_tasks[sched_current_tid].state = SCHED_SLEEPING;
    /* 64-bit arithmetic: an arbitrary unsigned n cannot wrap around into
     * "ready immediately". */
    sched_tasks[sched_current_tid].wake_tick =
        sched_clock + (unsigned long long)ticks + 1ULL;
    return 0;
}

int sched_wake(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return 0;
    if (sched_tasks[tid].state != SCHED_SLEEPING)
        return 0;   /* READY / ZOMBIE / unknown: no state change */
    sched_tasks[tid].state = SCHED_READY;
    sched_tasks[tid].wake_tick = 0;   /* discard the remaining sleep */
    sched_tasks[tid].ready_seq = ++sched_seq;
    return 1;
}

void sched_exit(void)
{
    if (sched_current_tid == SCHED_TID_NONE)
        return;     /* outside a task: no side effect */
    sched_tasks[sched_current_tid].state = SCHED_ZOMBIE;
}

/* Pick the READY task to run: highest priority, then the one that has been
 * READY the longest (FIFO), then the smaller tid. */
static int sched_select(void)
{
    int best = SCHED_TID_NONE;
    int tid;

    for (tid = 1; tid <= SCHED_MAX_TASKS; tid++) {
        if (sched_tasks[tid].state != SCHED_READY)
            continue;
        if (best == SCHED_TID_NONE) {
            best = tid;
            continue;
        }
        if (sched_tasks[tid].priority > sched_tasks[best].priority) {
            best = tid;
        } else if (sched_tasks[tid].priority == sched_tasks[best].priority) {
            if (sched_tasks[tid].ready_seq < sched_tasks[best].ready_seq)
                best = tid;
            else if (sched_tasks[tid].ready_seq == sched_tasks[best].ready_seq &&
                     tid < best)
                best = tid;
        }
    }
    return best;
}

int sched_run(int max_ticks)
{
    int advanced = 0;
    int tid;

    if (max_ticks < 0)
        return -1;

    while (advanced < max_ticks) {
        int live = 0;

        for (tid = 1; tid <= SCHED_MAX_TASKS; tid++) {
            if (sched_tasks[tid].state == SCHED_READY ||
                sched_tasks[tid].state == SCHED_SLEEPING) {
                live = 1;
                break;
            }
        }
        if (!live)
            break;  /* neither READY nor SLEEPING: stop early */

        sched_clock++;

        /* Expire sleeps: eligible again from wake_tick on. */
        for (tid = 1; tid <= SCHED_MAX_TASKS; tid++) {
            if (sched_tasks[tid].state == SCHED_SLEEPING &&
                sched_tasks[tid].wake_tick <= sched_clock) {
                sched_tasks[tid].state = SCHED_READY;
                sched_tasks[tid].wake_tick = 0;
                sched_tasks[tid].ready_seq = ++sched_seq;
            }
        }

        tid = sched_select();
        if (tid != SCHED_TID_NONE) {
            sched_current_tid = tid;
            sched_tasks[tid].fn(sched_tasks[tid].arg);
            sched_current_tid = SCHED_TID_NONE;
            /* Still READY after returning: back of the FIFO queue. */
            if (sched_tasks[tid].state == SCHED_READY)
                sched_tasks[tid].ready_seq = ++sched_seq;
        }
        advanced++;
    }
    return advanced;
}
