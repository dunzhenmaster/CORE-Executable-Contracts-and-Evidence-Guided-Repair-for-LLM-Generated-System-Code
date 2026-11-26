#include "kernel.h"

/*
 * Deterministic cooperative kernel (T4).
 *
 * Fixed-table bookkeeping only: no system allocator, no threads, no
 * signals, no atomics. The caller drives the system with k_run(); one
 * step invokes one READY thread's function exactly once.
 *
 * Threads: a thread is always in exactly one of these situations:
 *   - UNUSED / EXITED: in no queue at all
 *   - READY: in the ready FIFO (or currently running, having been
 *     dequeued for its step)
 *   - BLOCKED: in exactly one waiter queue (a lock's queue, a condition
 *     variable's queue, or the join list of some target thread)
 */

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;          /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    int ready_next;     /* link in the READY FIFO */
    int wq_next;        /* link in a waiter queue (lock / cond / join) */
    int wait_kind;      /* W_NONE / W_LOCK / W_COND / W_JOIN */
    int wait_obj;       /* lock handle, cond handle, or join target tid */
    int wait_lock;      /* lock a cond waiter must reacquire */
    int cond_woken;     /* cond wait was signalled: next retry returns 0 */
    int join_satisfied; /* joined thread has exited: next retry returns 0 */
    int join_target;    /* tid whose exit satisfied the join */
} k_thread_t;

typedef struct {
    int in_use;
    int owner;          /* owning tid, or K_TID_NONE */
    int q_head, q_tail; /* FIFO queue of blocked acquirers */
} k_lock_t;

typedef struct {
    int in_use;
    int q_head, q_tail; /* FIFO queue of blocked cond waiters */
} k_cond_t;

enum {
    W_NONE = 0,
    W_LOCK = 1,
    W_COND = 2,
    W_JOIN = 3
};

static k_thread_t g_threads[K_MAX_THREADS];
static k_lock_t   g_locks[K_MAX_LOCKS];
static k_cond_t   g_conds[K_MAX_CONDS];
static int        g_join_head[K_MAX_THREADS];
static int        g_join_tail[K_MAX_THREADS];

static int g_ready_head = -1;
static int g_ready_tail = -1;
static int g_current = K_TID_NONE;

/* ---- READY FIFO ---- */

static void ready_enqueue(int tid)
{
    g_threads[tid].ready_next = -1;
    if (g_ready_tail == -1)
        g_ready_head = tid;
    else
        g_threads[g_ready_tail].ready_next = tid;
    g_ready_tail = tid;
}

static int ready_dequeue(void)
{
    int tid = g_ready_head;

    if (tid == -1)
        return -1;
    g_ready_head = g_threads[tid].ready_next;
    if (g_ready_head == -1)
        g_ready_tail = -1;
    g_threads[tid].ready_next = -1;
    return tid;
}

/* ---- waiter queues (singly linked, head/tail) ---- */

static void wq_push_back(int *head, int *tail, int tid)
{
    g_threads[tid].wq_next = -1;
    if (*tail == -1)
        *head = tid;
    else
        g_threads[*tail].wq_next = tid;
    *tail = tid;
}

static void wq_push_front(int *head, int *tail, int tid)
{
    g_threads[tid].wq_next = *head;
    if (*head == -1)
        *tail = tid;
    *head = tid;
}

static int wq_pop_front(int *head, int *tail)
{
    int tid = *head;

    if (tid == -1)
        return -1;
    *head = g_threads[tid].wq_next;
    if (*head == -1)
        *tail = -1;
    g_threads[tid].wq_next = -1;
    return tid;
}

static void wq_remove(int *head, int *tail, int tid)
{
    int prev = -1;
    int cur = *head;

    while (cur != -1 && cur != tid) {
        prev = cur;
        cur = g_threads[cur].wq_next;
    }
    if (cur == -1)
        return;
    if (prev == -1)
        *head = g_threads[cur].wq_next;
    else
        g_threads[prev].wq_next = g_threads[cur].wq_next;
    if (*tail == cur)
        *tail = prev;
    g_threads[cur].wq_next = -1;
}

/* Hand ownership of a lock to its longest-waiting queued thread (§5.3). */
static void lock_handoff(int lock)
{
    int t = wq_pop_front(&g_locks[lock].q_head, &g_locks[lock].q_tail);

    if (t != -1) {
        g_locks[lock].owner = t;
        g_threads[t].state = K_READY;
        g_threads[t].wait_kind = W_NONE;
        ready_enqueue(t);
    } else {
        g_locks[lock].owner = K_TID_NONE;
    }
}

/* Remove a (pathologically) blocked thread from whatever queue it sits in. */
static void unlink_blocked(int tid)
{
    switch (g_threads[tid].wait_kind) {
    case W_LOCK:
        wq_remove(&g_locks[g_threads[tid].wait_obj].q_head,
                  &g_locks[g_threads[tid].wait_obj].q_tail, tid);
        break;
    case W_COND:
        wq_remove(&g_conds[g_threads[tid].wait_obj].q_head,
                  &g_conds[g_threads[tid].wait_obj].q_tail, tid);
        break;
    case W_JOIN:
        wq_remove(&g_join_head[g_threads[tid].wait_obj],
                  &g_join_tail[g_threads[tid].wait_obj], tid);
        break;
    default:
        break;
    }
}

/* ---- public API ---- */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_threads[i].state = K_UNUSED;
        g_threads[i].ready_next = -1;
        g_threads[i].wq_next = -1;
        g_threads[i].wait_kind = W_NONE;
        g_threads[i].wait_obj = -1;
        g_threads[i].wait_lock = -1;
        g_threads[i].cond_woken = 0;
        g_threads[i].join_satisfied = 0;
        g_threads[i].join_target = -1;
        g_join_head[i] = -1;
        g_join_tail[i] = -1;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].in_use = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].q_head = -1;
        g_locks[i].q_tail = -1;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].in_use = 0;
        g_conds[i].q_head = -1;
        g_conds[i].q_tail = -1;
    }
    g_ready_head = -1;
    g_ready_tail = -1;
    g_current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == NULL)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        /* The slot of an exited thread is reusable by later spawns, but
         * never reuse the slot of the thread that is currently running
         * (it called k_exit() and is still executing this invocation). */
        if (g_threads[i].state == K_UNUSED ||
            (g_threads[i].state == K_EXITED && i != g_current)) {
            g_threads[i].fn = fn;
            g_threads[i].arg = arg;
            g_threads[i].state = K_READY;
            g_threads[i].ready_next = -1;
            g_threads[i].wq_next = -1;
            g_threads[i].wait_kind = W_NONE;
            g_threads[i].wait_obj = -1;
            g_threads[i].wait_lock = -1;
            g_threads[i].cond_woken = 0;
            g_threads[i].join_satisfied = 0;
            g_threads[i].join_target = -1;
            g_join_head[i] = -1;
            g_join_tail[i] = -1;
            ready_enqueue(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return g_threads[tid].state;
}

int k_current(void)
{
    return g_current;
}

int k_run(int max_steps)
{
    int steps = 0;
    int tid;

    if (max_steps < 0)
        return -1;
    while (steps < max_steps) {
        tid = ready_dequeue();
        if (tid == -1)
            break;
        if (g_threads[tid].state != K_READY)
            continue; /* defensive; unreachable under the invariants */
        g_current = tid;
        g_threads[tid].fn(g_threads[tid].arg);
        g_current = K_TID_NONE;
        steps++;
        if (g_threads[tid].state == K_READY)
            ready_enqueue(tid); /* plain return (or k_yield): back of queue */
    }
    return steps;
}

void k_yield(void)
{
    /* A normal return from the thread function already moves the caller to
     * the back of the READY queue; outside a step there is nothing to do. */
}

void k_exit(void)
{
    int tid = g_current;
    int j;

    if (tid == K_TID_NONE)
        return;
    if (g_threads[tid].state == K_BLOCKED)
        unlink_blocked(tid);
    g_threads[tid].state = K_EXITED;
    g_threads[tid].wait_kind = W_NONE;

    /* Wake every thread blocked in k_join(tid), in join order. */
    while ((j = wq_pop_front(&g_join_head[tid], &g_join_tail[tid])) != -1) {
        g_threads[j].state = K_READY;
        g_threads[j].wait_kind = W_NONE;
        g_threads[j].join_satisfied = 1;
        g_threads[j].join_target = tid;
        ready_enqueue(j);
    }
}

int k_join(int tid)
{
    int me = g_current;

    if (me == K_TID_NONE)
        return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;
    if (tid == me)
        return -K_EINVAL;
    if (g_threads[me].state == K_BLOCKED)
        return K_PENDING; /* already blocked: never enqueue twice */
    if (g_threads[me].join_satisfied && g_threads[me].join_target == tid) {
        g_threads[me].join_satisfied = 0;
        return 0;
    }
    if (g_threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (g_threads[tid].state == K_EXITED)
        return 0;
    wq_push_back(&g_join_head[tid], &g_join_tail[tid], me);
    g_threads[me].state = K_BLOCKED;
    g_threads[me].wait_kind = W_JOIN;
    g_threads[me].wait_obj = tid;
    return K_PENDING;
}

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].in_use) {
            g_locks[i].in_use = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].q_head = -1;
            g_locks[i].q_tail = -1;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int me = g_current;

    if (me == K_TID_NONE)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].in_use)
        return -K_EINVAL;
    if (g_locks[lock].owner == me)
        return 0; /* already holds it: the retry completes */
    if (g_threads[me].state == K_BLOCKED)
        return K_PENDING; /* already blocked: no duplicate enqueue */
    if (g_locks[lock].owner == K_TID_NONE) {
        g_locks[lock].owner = me;
        return 0;
    }
    wq_push_back(&g_locks[lock].q_head, &g_locks[lock].q_tail, me);
    g_threads[me].state = K_BLOCKED;
    g_threads[me].wait_kind = W_LOCK;
    g_threads[me].wait_obj = lock;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int me = g_current;

    if (me == K_TID_NONE)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].in_use)
        return -K_EINVAL;
    if (g_locks[lock].owner != me)
        return -K_EPERM; /* state unchanged */
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].in_use)
        return -K_EINVAL;
    if (g_locks[lock].owner != K_TID_NONE || g_locks[lock].q_head != -1)
        return -K_EBUSY; /* state unchanged */
    g_locks[lock].in_use = 0;
    g_locks[lock].owner = K_TID_NONE;
    g_locks[lock].q_head = -1;
    g_locks[lock].q_tail = -1;
    return 0;
}

int k_lock_owner(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].in_use)
        return K_TID_NONE;
    return g_locks[lock].owner;
}

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].in_use) {
            g_conds[i].in_use = 1;
            g_conds[i].q_head = -1;
            g_conds[i].q_tail = -1;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int me = g_current;

    if (me == K_TID_NONE)
        return -K_EINVAL;
    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].in_use)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].in_use)
        return -K_EINVAL;
    if (g_locks[lock].owner != me)
        return -K_EINVAL; /* caller must own the lock; state unchanged */
    if (g_threads[me].state == K_BLOCKED)
        return K_PENDING; /* defensive: never enqueue twice */
    if (g_threads[me].cond_woken) {
        /* Woken by signal/broadcast and holding the lock again. */
        g_threads[me].cond_woken = 0;
        return 0; /* returns holding the lock */
    }
    lock_handoff(lock); /* release the lock per §5.3 */
    wq_push_back(&g_conds[cond].q_head, &g_conds[cond].q_tail, me);
    g_threads[me].state = K_BLOCKED;
    g_threads[me].wait_kind = W_COND;
    g_threads[me].wait_obj = cond;
    g_threads[me].wait_lock = lock;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int t, lock;

    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].in_use)
        return -K_EINVAL;
    if (g_conds[cond].q_head == -1)
        return 0; /* no waiters: nothing to do, nothing remembered */
    t = wq_pop_front(&g_conds[cond].q_head, &g_conds[cond].q_tail);
    lock = g_threads[t].wait_lock;
    g_threads[t].cond_woken = 1;
    if (g_locks[lock].owner == K_TID_NONE) {
        /* Lock is free: the waiter takes ownership and becomes READY. */
        g_locks[lock].owner = t;
        g_threads[t].state = K_READY;
        g_threads[t].wait_kind = W_NONE;
        ready_enqueue(t);
    } else {
        /* Move to the front of the lock's queue; stays BLOCKED until it
         * holds the lock. */
        wq_push_front(&g_locks[lock].q_head, &g_locks[lock].q_tail, t);
        g_threads[t].wait_kind = W_LOCK;
        g_threads[t].wait_obj = lock;
    }
    return 0;
}

int k_cond_broadcast(int cond)
{
    int list[K_MAX_THREADS];
    int n = 0;
    int i;

    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].in_use)
        return -K_EINVAL;
    while (g_conds[cond].q_head != -1)
        list[n++] = wq_pop_front(&g_conds[cond].q_head,
                                 &g_conds[cond].q_tail);

    /* First pass, FIFO order: if a waiter's lock is free, only the cond
     * queue's head for that lock takes ownership immediately. */
    for (i = 0; i < n; i++) {
        int t = list[i];
        int lock = g_threads[t].wait_lock;

        g_threads[t].cond_woken = 1;
        if (g_locks[lock].owner == K_TID_NONE) {
            g_locks[lock].owner = t;
            g_threads[t].state = K_READY;
            g_threads[t].wait_kind = W_NONE;
            ready_enqueue(t);
        }
    }
    /* Second pass, reverse order with push-to-front, so the remaining
     * waiters land at the front of their lock's queue preserving their
     * relative FIFO order. */
    for (i = n - 1; i >= 0; i--) {
        int t = list[i];
        int lock;

        if (g_threads[t].state == K_READY)
            continue; /* granted ownership in the first pass */
        lock = g_threads[t].wait_lock;
        wq_push_front(&g_locks[lock].q_head, &g_locks[lock].q_tail, t);
        g_threads[t].wait_kind = W_LOCK;
        g_threads[t].wait_obj = lock;
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].in_use)
        return -K_EINVAL;
    if (g_conds[cond].q_head != -1)
        return -K_EBUSY; /* state unchanged */
    g_conds[cond].in_use = 0;
    g_conds[cond].q_head = -1;
    g_conds[cond].q_tail = -1;
    return 0;
}
