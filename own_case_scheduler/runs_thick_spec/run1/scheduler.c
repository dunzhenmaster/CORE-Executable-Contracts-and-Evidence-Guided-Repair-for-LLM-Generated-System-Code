/*
 * scheduler.c - small deterministic priority scheduler.
 *
 * See scheduler.h for the model and policy. All bookkeeping lives in the
 * fixed task table and in statics owned by this translation unit; no heap,
 * no threads, no signals.
 */

#include "scheduler.h"
#include <limits.h>

/*
 * One slot per possible task. tid == (index + 1), so tids are >= 1 and the
 * slot of an exited (ZOMBIE) task is reused by later spawns.
 */
typedef struct {
    sched_task_fn      fn;
    void              *arg;
    int                state;       /* SCHED_UNUSED / READY / SLEEPING / ZOMBIE */
    int                priority;    /* [SCHED_PRIO_MIN, SCHED_PRIO_MAX]        */

    unsigned long long seq;         /* FIFO stamp: smaller == READY longer     */
    unsigned long long ready_tick;  /* first tick at which the task is eligible */
    unsigned long long wake_tick;   /* SLEEPING: tick at which it becomes READY */
} sched_slot;

static sched_slot          g_slots[SCHED_MAX_TASKS];

/* The clock: number of ticks advanced so far. Ticks are numbered 1,2,3,... */
static unsigned long long  g_clock;

/* Monotonic stamp used to order the READY set (FIFO within a priority). */
static unsigned long long  g_seq;

/* Task currently being invoked, or SCHED_TID_NONE outside any task. */
static int                 g_current;

void sched_init(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        g_slots[i].fn         = NULL;
        g_slots[i].arg        = NULL;
        g_slots[i].state      = SCHED_UNUSED;
        g_slots[i].priority   = SCHED_PRIO_MIN;
        g_slots[i].seq        = 0;
        g_slots[i].ready_tick = 0;
        g_slots[i].wake_tick  = 0;
    }
    g_clock   = 0;
    g_seq     = 0;
    g_current = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    int i;

    if (fn == NULL)
        return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX)
        return SCHED_TID_NONE;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_slots[i].state == SCHED_UNUSED ||
            g_slots[i].state == SCHED_ZOMBIE) {
            g_slots[i].fn         = fn;
            g_slots[i].arg        = arg;
            g_slots[i].priority   = priority;
            g_slots[i].state      = SCHED_READY;
            g_slots[i].ready_tick = g_clock + 1;   /* eligible from next tick */
            g_slots[i].wake_tick  = 0;
            g_slots[i].seq        = ++g_seq;
            return i + 1;
        }
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return SCHED_UNUSED;
    return g_slots[tid - 1].state;
}

int sched_current(void)
{
    return g_current;
}

int sched_sleep(unsigned ticks)
{
    sched_slot *t;
    unsigned long long n, base, wake;

    if (g_current == SCHED_TID_NONE)
        return -1;

    t = &g_slots[g_current - 1];
    if (t->state == SCHED_ZOMBIE)
        return 0;                       /* already exited: keep it a zombie */

    if (ticks == 0) {
        /* Skip no tick: stay READY, eligible again next tick. */
        t->state = SCHED_READY;
        return 0;
    }

    /* Called during tick k: skipped ticks are k+1 .. k+n, so the task is
     * eligible again from tick k+n+1. Clamp instead of wrapping so that a
     * huge unsigned value cannot make the task ready immediately. */
    n    = (unsigned long long)ticks;
    base = g_clock + 1;
    if (n > (unsigned long long)ULLONG_MAX - base)
        wake = (unsigned long long)ULLONG_MAX;
    else
        wake = base + n;

    t->state      = SCHED_SLEEPING;
    t->wake_tick  = wake;
    t->ready_tick = wake;
    return 0;
}

int sched_wake(int tid)
{
    sched_slot *t;

    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return 0;

    t = &g_slots[tid - 1];
    if (t->state != SCHED_SLEEPING)
        return 0;

    t->state      = SCHED_READY;
    t->ready_tick = g_clock + 1;        /* eligible from the next tick */
    t->wake_tick  = 0;
    t->seq        = ++g_seq;            /* joins the back of its priority */
    return 1;
}

void sched_exit(void)
{
    if (g_current == SCHED_TID_NONE)
        return;
    g_slots[g_current - 1].state = SCHED_ZOMBIE;
}

/* Promote every sleeper whose sleep has expired, in slot (tid) order so that
 * simultaneous expiries are ordered by task id. */
static void promote_sleepers(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_slots[i].state == SCHED_SLEEPING &&
            g_slots[i].wake_tick <= g_clock) {
            g_slots[i].state      = SCHED_READY;
            g_slots[i].ready_tick = g_clock;
            g_slots[i].seq        = ++g_seq;
        }
    }
}

int sched_run(int max_ticks)
{
    int advanced = 0;

    if (max_ticks < 0)
        return -1;

    while (advanced < max_ticks) {
        int any_ready = 0;
        int any_sleep = 0;
        int i, sel = -1;

        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (g_slots[i].state == SCHED_READY)
                any_ready = 1;
            else if (g_slots[i].state == SCHED_SLEEPING)
                any_sleep = 1;
        }
        if (!any_ready && !any_sleep)
            break;                      /* nothing could ever run again */

        g_clock++;
        advanced++;
        promote_sleepers();

        /* Pick: highest priority; then smallest FIFO stamp (READY longest);
         * then lowest tid. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            sched_slot *c = &g_slots[i];

            if (c->state != SCHED_READY || c->ready_tick > g_clock)
                continue;

            if (sel < 0) {
                sel = i;
                continue;
            }

            {
                sched_slot *s = &g_slots[sel];
                int better = 0;

                if (c->priority > s->priority)
                    better = 1;
                else if (c->priority == s->priority) {
                    if (c->seq < s->seq)
                        better = 1;
                    else if (c->seq == s->seq && i < sel)
                        better = 1;
                }
                if (better)
                    sel = i;
            }
        }

        if (sel >= 0) {
            sched_slot *t = &g_slots[sel];

            t->seq = ++g_seq;           /* requeue: loses its turn until peers run */
            g_current = sel + 1;
            t->fn(t->arg);
            g_current = SCHED_TID_NONE;
        }
    }

    return advanced;
}
