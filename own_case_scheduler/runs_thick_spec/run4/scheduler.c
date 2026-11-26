/*
 * Deterministic priority scheduler.
 *
 * Bookkeeping lives entirely in a fixed task table plus a handful of
 * scheduler-owned statics. No allocation, no threads, no signals.
 */

#include "scheduler.h"

#include <limits.h>

typedef struct {
    int             used;        /* slot holds a live (ready/sleeping) or zombie task */
    int             state;       /* SCHED_READY / SCHED_SLEEPING / SCHED_ZOMBIE */
    int             priority;    /* 0..7 */
    int             tid;         /* id == slot index + 1 */
    sched_task_fn   fn;
    void           *arg;
    unsigned long long ready_seq;/* FIFO key: smaller == ready longer */
    unsigned long long wake_tick;/* first tick (inclusive) a sleeping task is eligible */
} sched_slot;

static sched_slot        g_slots[SCHED_MAX_TASKS];
static unsigned long long g_now;         /* ticks advanced so far; tick k => k */
static int               g_current;      /* tid being invoked, else SCHED_TID_NONE */
static unsigned long long g_seq;         /* monotonic FIFO sequence source */

/* --- small helpers -------------------------------------------------------- */

static int slot_of(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return -1;
    return tid - 1;
}

static int any_ready(void)
{
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_slots[i].used && g_slots[i].state == SCHED_READY)
            return 1;
    }
    return 0;
}

static int any_sleeping(void)
{
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_slots[i].used && g_slots[i].state == SCHED_SLEEPING)
            return 1;
    }
    return 0;
}

/* Choose the READY task: highest priority, then oldest ready_seq,
 * then lowest tid. Returns a slot index or -1. */
static int select_ready(void)
{
    int best = -1;
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        sched_slot *s = &g_slots[i];
        if (!s->used || s->state != SCHED_READY)
            continue;

        if (best < 0) {
            best = i;
            continue;
        }

        sched_slot *b = &g_slots[best];
        if (s->priority > b->priority) {
            best = i;
        } else if (s->priority == b->priority) {
            if (s->ready_seq < b->ready_seq) {
                best = i;
            } else if (s->ready_seq == b->ready_seq && s->tid < b->tid) {
                best = i;
            }
        }
    }
    return best;
}

/* --- public API ----------------------------------------------------------- */

void sched_init(void)
{
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        g_slots[i].used       = 0;
        g_slots[i].state      = SCHED_UNUSED;
        g_slots[i].priority   = 0;
        g_slots[i].tid        = i + 1;
        g_slots[i].fn         = NULL;
        g_slots[i].arg        = NULL;
        g_slots[i].ready_seq  = 0;
        g_slots[i].wake_tick  = 0;
    }
    g_now     = 0;
    g_current = SCHED_TID_NONE;
    g_seq     = 0;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    int i;
    int idx = -1;

    if (fn == NULL)
        return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX)
        return SCHED_TID_NONE;

    /* Prefer a never-used slot, then fall back to a zombie's slot. */
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (!g_slots[i].used) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (g_slots[i].used && g_slots[i].state == SCHED_ZOMBIE) {
                idx = i;
                break;
            }
        }
    }
    if (idx < 0)
        return SCHED_TID_NONE;

    g_slots[idx].used      = 1;
    g_slots[idx].state     = SCHED_READY;
    g_slots[idx].priority  = priority;
    g_slots[idx].tid       = idx + 1;
    g_slots[idx].fn        = fn;
    g_slots[idx].arg       = arg;
    g_slots[idx].wake_tick = 0;
    g_slots[idx].ready_seq = ++g_seq;

    return g_slots[idx].tid;
}

int sched_state(int tid)
{
    int idx = slot_of(tid);
    if (idx < 0 || !g_slots[idx].used)
        return SCHED_UNUSED;
    return g_slots[idx].state;
}

int sched_current(void)
{
    return g_current;
}

int sched_sleep(unsigned ticks)
{
    int idx = slot_of(g_current);
    sched_slot *s;

    if (idx < 0)
        return -1;               /* called outside a task */

    s = &g_slots[idx];
    if (s->state == SCHED_ZOMBIE)
        return 0;                /* already gone; nothing to do */

    if (ticks == 0) {
        /* Skip no tick: remain READY (keeping FIFO position), eligible next tick. */
        s->state = SCHED_READY;
        return 0;
    }

    s->state = SCHED_SLEEPING;
    if (g_now > ULLONG_MAX - (unsigned long long)ticks - 1ULL)
        s->wake_tick = ULLONG_MAX;               /* saturate: don't wrap to "ready now" */
    else
        s->wake_tick = g_now + (unsigned long long)ticks + 1ULL;
    return 0;
}

int sched_wake(int tid)
{
    int idx = slot_of(tid);
    sched_slot *s;

    if (idx < 0 || !g_slots[idx].used)
        return 0;

    s = &g_slots[idx];
    if (s->state != SCHED_SLEEPING)
        return 0;

    s->state     = SCHED_READY;
    s->ready_seq = ++g_seq;      /* newly ready: joins the back of its class */
    s->wake_tick = 0;
    return 1;
}

void sched_exit(void)
{
    int idx = slot_of(g_current);
    if (idx < 0)
        return;                  /* no effect outside a task */
    if (g_slots[idx].state == SCHED_ZOMBIE)
        return;
    g_slots[idx].state = SCHED_ZOMBIE;
}

int sched_run(int max_ticks)
{
    int advanced = 0;
    int i;

    if (max_ticks < 0)
        return -1;

    for (i = 0; i < max_ticks; i++) {
        int sel;
        int j;

        if (!any_ready() && !any_sleeping())
            break;               /* the clock can never make anything runnable */

        g_now++;                 /* advance to tick g_now */

        /* Expire sleeps that become eligible this tick. */
        for (j = 0; j < SCHED_MAX_TASKS; j++) {
            sched_slot *s = &g_slots[j];
            if (s->used && s->state == SCHED_SLEEPING && s->wake_tick <= g_now) {
                s->state     = SCHED_READY;
                s->ready_seq = ++g_seq;
            }
        }

        /* Invoke exactly one READY task, if any. */
        sel = select_ready();
        if (sel >= 0) {
            g_current = g_slots[sel].tid;
            g_slots[sel].fn(g_slots[sel].arg);
            g_current = SCHED_TID_NONE;
        }

        advanced++;
    }

    return advanced;
}
