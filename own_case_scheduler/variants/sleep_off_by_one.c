/*
 * Reference implementation of scheduler.h, used to calibrate the hidden suite.
 * Not given to the coding agent. Follows the contract in harness/requirements.md.
 */
#include "scheduler.h"

typedef struct {
    sched_task_fn fn;
    void *arg;
    int priority;
    int state;
    unsigned long long ready_at;  /* tick when the task became READY (FIFO key) */
    unsigned long long seq;       /* FIFO tie-break */
    unsigned long long wake_at;   /* for SLEEPING: first tick when it is eligible */
} task_slot;

static task_slot g_slots[SCHED_MAX_TASKS + 1]; /* index 1..SCHED_MAX_TASKS = tids */
static unsigned long long g_tick;
static unsigned long long g_seq;
static int g_current;

void sched_init(void) {
    for (int i = 0; i <= SCHED_MAX_TASKS; i++) {
        g_slots[i].fn = NULL;
        g_slots[i].arg = NULL;
        g_slots[i].priority = 0;
        g_slots[i].state = SCHED_UNUSED;
        g_slots[i].ready_at = 0;
        g_slots[i].seq = 0;
        g_slots[i].wake_at = 0;
    }
    g_tick = 0;
    g_seq = 0;
    g_current = SCHED_TID_NONE;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    if (fn == NULL) return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX) return SCHED_TID_NONE;
    for (int i = 1; i <= SCHED_MAX_TASKS; i++) {
        /* a slot whose task exited is reusable */
        if (g_slots[i].state != SCHED_UNUSED && g_slots[i].state != SCHED_ZOMBIE) continue;
        g_slots[i].fn = fn;
        g_slots[i].arg = arg;
        g_slots[i].priority = priority;
        g_slots[i].state = SCHED_READY;
        g_slots[i].ready_at = g_tick;
        g_slots[i].seq = ++g_seq;
        return i;
    }
    return SCHED_TID_NONE;
}

int sched_state(int tid) {
    if (tid < 1 || tid > SCHED_MAX_TASKS) return SCHED_UNUSED;
    return g_slots[tid].state;
}

int sched_current(void) { return g_current; }

int sched_sleep(unsigned ticks) {
    if (g_current == SCHED_TID_NONE) return -1;
    task_slot *t = &g_slots[g_current];
    /* VARIANT: off-by-one, sleep(n) skips only n-1 ticks */
    unsigned long long wake = g_tick + (unsigned long long)ticks;
    if (wake < g_tick) wake = (unsigned long long)-1; /* saturate on overflow */
    t->state = SCHED_SLEEPING;
    t->wake_at = wake;
    return 0;
}

int sched_wake(int tid) {
    if (tid < 1 || tid > SCHED_MAX_TASKS) return 0;
    if (g_slots[tid].state != SCHED_SLEEPING) return 0;
    g_slots[tid].state = SCHED_READY;
    g_slots[tid].ready_at = g_tick;
    g_slots[tid].seq = ++g_seq;
    return 1;
}

void sched_exit(void) {
    if (g_current == SCHED_TID_NONE) return;
    g_slots[g_current].state = SCHED_ZOMBIE;
}

static int better(int i, int j) { /* is task i strictly preferred over task j? */
    const task_slot *a = &g_slots[i];
    const task_slot *b = &g_slots[j];
    if (a->priority != b->priority) return a->priority > b->priority;
    if (a->ready_at != b->ready_at) return a->ready_at < b->ready_at;
    if (a->seq != b->seq) return a->seq < b->seq;
    return i < j;
}

static int pick_best(void) {
    int best = SCHED_TID_NONE;
    for (int i = 1; i <= SCHED_MAX_TASKS; i++) {
        if (g_slots[i].state != SCHED_READY) continue;
        if (best == SCHED_TID_NONE || better(i, best)) best = i;
    }
    return best;
}

static int any_sleeping(void) {
    for (int i = 1; i <= SCHED_MAX_TASKS; i++)
        if (g_slots[i].state == SCHED_SLEEPING) return 1;
    return 0;
}

int sched_run(int max_ticks) {
    if (max_ticks < 0) return -1;
    int advanced = 0;
    for (int i = 0; i < max_ticks; i++) {
        unsigned long long next = g_tick + 1;
        for (int k = 1; k <= SCHED_MAX_TASKS; k++) {
            if (g_slots[k].state == SCHED_SLEEPING && g_slots[k].wake_at <= next) {
                g_slots[k].state = SCHED_READY;
                g_slots[k].ready_at = next;
                g_slots[k].seq = ++g_seq;
            }
        }
        int tid = pick_best();
        if (tid == SCHED_TID_NONE) {
            if (!any_sleeping()) break;  /* nothing can become runnable again */
            g_tick = next;               /* idle tick: the clock still advances */
            advanced++;
            continue;
        }
        g_tick = next;
        advanced++;
        task_slot *t = &g_slots[tid];
        g_current = tid;
        t->fn(t->arg);
        g_current = SCHED_TID_NONE;
        if (t->state == SCHED_READY) { /* returned without blocking: back of the queue */
            t->ready_at = g_tick;
            t->seq = ++g_seq;
        }
    }
    return advanced;
}
