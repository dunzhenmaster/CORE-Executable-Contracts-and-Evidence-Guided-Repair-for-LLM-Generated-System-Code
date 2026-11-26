#include "scheduler.h"

/*
 * Deterministic priority scheduler.
 *
 * Bookkeeping lives entirely in a fixed table plus a few static scalars, so no
 * dynamic allocation, threads or signals are used.
 *
 * Clock: a global tick counter, incremented once per tick. Tick k is the k-th
 * tick advanced. During tick k at most one READY task is invoked.
 */

struct sched_task {
    sched_task_fn      fn;         /* NULL when the slot is free        */
    void              *arg;
    int                prio;       /* valid only when in use            */
    int                state;      /* SCHED_UNUSED/READY/SLEEPING/ZOMBIE*/
    unsigned long long ready_seq;  /* FIFO stamp: when it entered READY */
    unsigned long long wake_tick;  /* first tick it is eligible (sleeper)*/
};

static struct sched_task table[SCHED_MAX_TASKS];
static unsigned long long  clock_now;     /* ticks advanced so far          */
static unsigned long long  seq_counter;   /* monotonic FIFO stamp source    */
static int                 current_tid;   /* tid being invoked, or NONE     */

/* Entries of a table slot: index -> id (ids are >= 1). */
static int idx_to_tid(int idx)
{
    return idx + 1;
}

/* Id -> table index, or -1 for an unknown/invalid id. */
static int tid_to_idx(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return -1;
    return tid - 1;
}

static unsigned long long next_seq(void)
{
    return ++seq_counter;
}

/* Mark a slot READY and give it a fresh FIFO stamp. */
static void make_ready(int idx)
{
    table[idx].state     = SCHED_READY;
    table[idx].ready_seq = next_seq();
    table[idx].wake_tick = 0;
}

static int any_ready_or_sleeping(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (table[i].state == SCHED_READY ||
            table[i].state == SCHED_SLEEPING)
            return 1;
    }
    return 0;
}

/*
 * Pick the READY task with the highest priority; break ties by the earliest
 * time it entered READY (FIFO, i.e. the smallest ready_seq), then by the lowest
 * task id. Returns a table index or SCHED_TID_NONE (-1).
 */
static int select_ready(void)
{
    int sel = SCHED_TID_NONE;
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (table[i].state != SCHED_READY)
            continue;

        if (sel == SCHED_TID_NONE) {
            sel = i;
            continue;
        }

        if (table[i].prio > table[sel].prio) {
            sel = i;
        } else if (table[i].prio == table[sel].prio) {
            /* i is a higher slot index than sel, so a strict "<" keeps the
             * earlier (lower) id when the stamps are equal. */
            if (table[i].ready_seq < table[sel].ready_seq)
                sel = i;
        }
    }

    return sel;
}

void sched_init(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        table[i].fn         = NULL;
        table[i].arg        = NULL;
        table[i].prio       = 0;
        table[i].state      = SCHED_UNUSED;
        table[i].ready_seq  = 0;
        table[i].wake_tick  = 0;
    }

    clock_now   = 0;
    seq_counter = 0;
    current_tid = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    int i;

    if (fn == NULL)
        return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX)
        return SCHED_TID_NONE;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        /* A slot is free when it was never used or its task has exited. */
        if (table[i].state == SCHED_UNUSED || table[i].state == SCHED_ZOMBIE) {
            table[i].fn    = fn;
            table[i].arg   = arg;
            table[i].prio  = priority;
            make_ready(i);
            return idx_to_tid(i);
        }
    }

    return SCHED_TID_NONE;
}

int sched_state(int tid)
{
    int idx = tid_to_idx(tid);

    if (idx < 0)
        return SCHED_UNUSED;
    return table[idx].state;
}

int sched_current(void)
{
    return current_tid;
}

int sched_sleep(unsigned ticks)
{
    int idx;

    if (current_tid == SCHED_TID_NONE)
        return -1;

    idx = tid_to_idx(current_tid);

    if (ticks == 0) {
        /* Skips no tick: the task stays READY (its FIFO position is kept). */
        table[idx].state = SCHED_READY;
        return 0;
    }

    table[idx].state = SCHED_SLEEPING;
    /* Not invoked during clock+1 .. clock+ticks; eligible from
     * clock+ticks+1. The wide type keeps huge unsigned values from
     * wrapping around into "ready immediately". */
    table[idx].wake_tick = clock_now + (unsigned long long)ticks + 1ULL;
    return 0;
}

int sched_wake(int tid)
{
    int idx = tid_to_idx(tid);

    if (idx < 0)
        return 0;
    if (table[idx].state != SCHED_SLEEPING)
        return 0;

    make_ready(idx);
    return 1;
}

void sched_exit(void)
{
    int idx;

    if (current_tid == SCHED_TID_NONE)
        return;

    idx = tid_to_idx(current_tid);
    table[idx].state = SCHED_ZOMBIE;
}

int sched_run(int max_ticks)
{
    int advanced = 0;

    if (max_ticks < 0)
        return -1;

    while (advanced < max_ticks) {
        /* If nothing is READY and nothing is SLEEPING, no future tick could
         * ever make a task runnable, so stop early. */
        if (!any_ready_or_sleeping())
            break;

        clock_now++;
        advanced++;

        /* Wake sleepers whose sleep has expired for this tick. */
        {
            int i;
            for (i = 0; i < SCHED_MAX_TASKS; i++) {
                if (table[i].state == SCHED_SLEEPING &&
                    table[i].wake_tick <= clock_now) {
                    make_ready(i);
                }
            }
        }

        {
            int sel = select_ready();
            if (sel != SCHED_TID_NONE) {
                sched_task_fn fn  = table[sel].fn;
                void         *arg = table[sel].arg;

                current_tid = idx_to_tid(sel);
                fn(arg);
                current_tid = SCHED_TID_NONE;
            }
        }
    }

    return advanced;
}
