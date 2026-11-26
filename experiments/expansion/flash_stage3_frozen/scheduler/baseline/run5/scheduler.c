/*
 * Small deterministic priority scheduler.
 *
 * All bookkeeping lives in a fixed table of SCHED_MAX_TASKS slots; no dynamic
 * allocation, no threads, no signals.
 *
 * Model (see scheduler.h):
 *   - The clock counts ticks 1, 2, 3, ...
 *   - One call to sched_run() performs up to max_ticks ticks.
 *   - Each tick advances the clock by one, wakes sleepers whose deadline has
 *     come, and invokes exactly one READY task (if any).
 *   - Selection order: highest priority first, then the task that has been
 *     READY the longest, then the lower task id.
 */

#include "scheduler.h"

struct sched_slot {
    sched_task_fn fn;         /* task entry point                */
    void *arg;                /* user argument                   */
    int prio;                 /* clamped to [SCHED_PRIO_MIN, MAX]*/
    int state;                /* SCHED_*                          */
    int used;                 /* slot ever handed out            */
    unsigned long wake_tick;  /* tick at which a sleeper revives */
    unsigned long ready_seq;  /* smaller == READY for longer     */
};

static struct sched_slot g_slot[SCHED_MAX_TASKS];
static unsigned long g_clock;   /* last completed tick, starts at 0 */
static unsigned long g_seq;     /* monotonic READY-order stamp      */
static int g_current;           /* tid being invoked, or NONE       */

static int prio_clamp(int p)
{
    if (p < SCHED_PRIO_MIN) return SCHED_PRIO_MIN;
    if (p > SCHED_PRIO_MAX) return SCHED_PRIO_MAX;
    return p;
}

void sched_init(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        g_slot[i].fn = NULL;
        g_slot[i].arg = NULL;
        g_slot[i].prio = SCHED_PRIO_MIN;
        g_slot[i].state = SCHED_UNUSED;
        g_slot[i].used = 0;
        g_slot[i].wake_tick = 0;
        g_slot[i].ready_seq = 0;
    }
    g_clock = 0;
    g_seq = 0;
    g_current = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    int i;

    if (fn == NULL) return SCHED_TID_NONE;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (!g_slot[i].used) {
            g_slot[i].used = 1;
            g_slot[i].fn = fn;
            g_slot[i].arg = arg;
            g_slot[i].prio = prio_clamp(priority);
            g_slot[i].state = SCHED_READY;
            g_slot[i].wake_tick = 0;
            g_slot[i].ready_seq = g_seq++;
            return i + 1;
        }
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS) return SCHED_UNUSED;
    if (!g_slot[tid - 1].used) return SCHED_UNUSED;
    return g_slot[tid - 1].state;
}

int sched_current(void)
{
    return g_current;
}

int sched_sleep(unsigned ticks)
{
    struct sched_slot *t;

    if (g_current < 1 || g_current > SCHED_MAX_TASKS) return -1;

    t = &g_slot[g_current - 1];
    if (!t->used || t->state != SCHED_READY) return -1;

    if (ticks == 0) return 0;   /* no time to give up: stay READY */

    t->state = SCHED_SLEEPING;
    t->wake_tick = g_clock + (unsigned long)ticks;
    return 0;
}

int sched_wake(int tid)
{
    struct sched_slot *t;

    if (tid < 1 || tid > SCHED_MAX_TASKS) return 0;

    t = &g_slot[tid - 1];
    if (!t->used || t->state != SCHED_SLEEPING) return 0;

    t->state = SCHED_READY;
    t->wake_tick = 0;
    t->ready_seq = g_seq++;
    return 1;
}

void sched_exit(void)
{
    struct sched_slot *t;

    if (g_current < 1 || g_current > SCHED_MAX_TASKS) return;

    t = &g_slot[g_current - 1];
    if (!t->used) return;

    t->state = SCHED_ZOMBIE;
    g_current = SCHED_TID_NONE;
}

/* Pick the READY task that should run this tick, or -1. */
static int pick_ready(void)
{
    int best = -1;
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        const struct sched_slot *s = &g_slot[i];

        if (!s->used || s->state != SCHED_READY) continue;

        if (best < 0) {
            best = i;
            continue;
        }
        if (s->prio > g_slot[best].prio) {
            best = i;
        } else if (s->prio == g_slot[best].prio) {
            if (s->ready_seq < g_slot[best].ready_seq) {
                best = i;
            } else if (s->ready_seq == g_slot[best].ready_seq && i < best) {
                best = i;
            }
        }
    }
    return best;
}

int sched_run(int max_ticks)
{
    int advanced = 0;
    int i;

    if (max_ticks < 0) return -1;

    while (advanced < max_ticks) {
        int sel;
        int runnable_now_or_later = 0;

        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (!g_slot[i].used) continue;
            if (g_slot[i].state == SCHED_READY ||
                g_slot[i].state == SCHED_SLEEPING) {
                runnable_now_or_later = 1;
                break;
            }
        }
        if (!runnable_now_or_later) break;   /* nothing will ever run */

        g_clock++;

        /* Revive sleepers whose deadline has arrived. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (!g_slot[i].used) continue;
            if (g_slot[i].state == SCHED_SLEEPING &&
                g_slot[i].wake_tick <= g_clock) {
                g_slot[i].state = SCHED_READY;
                g_slot[i].wake_tick = 0;
                g_slot[i].ready_seq = g_seq++;
            }
        }

        sel = pick_ready();
        if (sel >= 0) {
            g_current = sel + 1;
            g_slot[sel].fn(g_slot[sel].arg);
            g_current = SCHED_TID_NONE;
        }

        advanced++;
    }

    return advanced;
}
