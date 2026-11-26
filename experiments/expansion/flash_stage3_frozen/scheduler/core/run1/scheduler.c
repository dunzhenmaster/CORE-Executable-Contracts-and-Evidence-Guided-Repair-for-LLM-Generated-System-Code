/*
 * Deterministic priority scheduler.
 *
 * Single-threaded, no allocation, no signals: all bookkeeping lives in the
 * fixed task table below plus a few module statics. One tick advances the
 * clock by one and invokes at most one READY task exactly once.
 */

#include "scheduler.h"

#include <limits.h>

typedef struct {
    sched_task_fn fn;            /* entry point                        */
    void *arg;                   /* opaque argument                    */
    int prio;                    /* [SCHED_PRIO_MIN, SCHED_PRIO_MAX]   */
    int state;                   /* SCHED_UNUSED/READY/SLEEPING/ZOMBIE */
    unsigned long long wake_tick;/* first tick it may run (SLEEPING)   */
    unsigned long long seq;      /* order in which it became READY     */
} sched_task_t;

static sched_task_t s_tasks[SCHED_MAX_TASKS];
static unsigned long long s_tick;        /* ticks elapsed, 0-based      */
static unsigned long long s_seq;         /* monotonically growing seq   */
static int s_current;                    /* tid being invoked, or NONE  */
static int s_current_exited;             /* current task called exit()  */

void sched_init(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; ++i) {
        s_tasks[i].fn = NULL;
        s_tasks[i].arg = NULL;
        s_tasks[i].prio = 0;
        s_tasks[i].state = SCHED_UNUSED;
        s_tasks[i].wake_tick = 0;
        s_tasks[i].seq = 0;
    }
    s_tick = 0;
    s_seq = 0;
    s_current = SCHED_TID_NONE;
    s_current_exited = 0;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    int i;

    if (fn == NULL)
        return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX)
        return SCHED_TID_NONE;

    /* Lowest free slot wins; ZOMBIE slots are reusable. */
    for (i = 0; i < SCHED_MAX_TASKS; ++i) {
        if (s_tasks[i].state == SCHED_UNUSED || s_tasks[i].state == SCHED_ZOMBIE) {
            s_tasks[i].fn = fn;
            s_tasks[i].arg = arg;
            s_tasks[i].prio = priority;
            s_tasks[i].state = SCHED_READY;
            s_tasks[i].wake_tick = 0;
            s_tasks[i].seq = s_seq++;
            return i + 1;
        }
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return SCHED_UNUSED;
    return s_tasks[tid - 1].state;
}

int sched_current(void)
{
    return s_current;
}

int sched_sleep(unsigned ticks)
{
    sched_task_t *t;
    unsigned long long n = (unsigned long long)ticks;

    if (s_current == SCHED_TID_NONE)
        return -1;

    t = &s_tasks[s_current - 1];
    if (t->state == SCHED_ZOMBIE)
        return 0;  /* already terminated; terminating wins */

    t->state = SCHED_SLEEPING;
    /* At tick k, sleeping n means: not called during k+1..k+n, selectable
     * from k+n+1 onwards. Saturate instead of wrapping for huge n. */
    if (n > ULLONG_MAX - s_tick - 1ULL)
        t->wake_tick = ULLONG_MAX;
    else
        t->wake_tick = s_tick + n + 1ULL;
    return 0;
}

int sched_wake(int tid)
{
    sched_task_t *t;

    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return 0;

    t = &s_tasks[tid - 1];
    if (t->state != SCHED_SLEEPING)
        return 0;

    t->state = SCHED_READY;
    t->wake_tick = 0;
    t->seq = s_seq++;
    return 1;
}

void sched_exit(void)
{
    if (s_current == SCHED_TID_NONE)
        return;

    s_tasks[s_current - 1].state = SCHED_ZOMBIE;
    s_current_exited = 1;
}

/* Highest priority, then oldest READY, then lowest tid. */
static int pick_ready(void)
{
    int best = -1;
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; ++i) {
        if (s_tasks[i].state != SCHED_READY)
            continue;
        if (best < 0) {
            best = i;
            continue;
        }
        if (s_tasks[i].prio != s_tasks[best].prio) {
            if (s_tasks[i].prio > s_tasks[best].prio)
                best = i;
            continue;
        }
        if (s_tasks[i].seq != s_tasks[best].seq) {
            if (s_tasks[i].seq < s_tasks[best].seq)
                best = i;
            continue;
        }
        if (i < best)
            best = i;
    }
    return best;
}

static int any_pending(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; ++i) {
        if (s_tasks[i].state == SCHED_READY || s_tasks[i].state == SCHED_SLEEPING)
            return 1;
    }
    return 0;
}

int sched_run(int max_ticks)
{
    int advanced = 0;

    if (max_ticks < 0)
        return -1;

    while (advanced < max_ticks) {
        int i;
        int idx;

        if (!any_pending())
            break;

        ++s_tick;
        ++advanced;

        /* Sleepers whose deadline has arrived become READY, in tid order. */
        for (i = 0; i < SCHED_MAX_TASKS; ++i) {
            if (s_tasks[i].state == SCHED_SLEEPING && s_tasks[i].wake_tick <= s_tick) {
                s_tasks[i].state = SCHED_READY;
                s_tasks[i].wake_tick = 0;
                s_tasks[i].seq = s_seq++;
            }
        }

        idx = pick_ready();
        if (idx >= 0) {
            sched_task_fn fn = s_tasks[idx].fn;
            void *arg = s_tasks[idx].arg;

            s_current = idx + 1;
            s_current_exited = 0;

            if (fn != NULL)
                fn(arg);

            /* A task that returned still READY moves to the tail of the
             * ready queue. SLEEPING/ZOMBIE keep the state it chose. */
            if (!s_current_exited && s_tasks[idx].state == SCHED_READY)
                s_tasks[idx].seq = s_seq++;

            s_current = SCHED_TID_NONE;
            s_current_exited = 0;
        }
    }
    return advanced;
}
