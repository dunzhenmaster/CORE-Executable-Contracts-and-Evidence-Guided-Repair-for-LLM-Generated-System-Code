#include "kernel.h"

/*
 * Deterministic cooperative kernel: the caller drives scheduling with
 * k_run(); one step invokes one READY thread function once. All state
 * lives in the fixed tables below.
 */

/* Internal-only thread state, in addition to the public K_* values. */
#define K_RUNNING 4

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    /* Locks handed to this thread by k_lock_release / a completed
     * k_cond_wait; the pending call returns 0 when the retried thread
     * invokes it again. Bit i corresponds to lock handle i. */
    unsigned int lock_grants;
    unsigned int cond_grants;
    int wait_lock;     /* lock a k_cond_wait caller released and waits on */
    int wait_is_cond;  /* nonzero while the thread sits in a lock queue as a cond waiter */
} k_thread_t;

static k_thread_t g_thr[K_MAX_THREADS];
static int g_current;

/* FIFO ready queue (ring buffer); a thread appears at most once. */
static int g_ready[K_MAX_THREADS];
static int g_ready_head;
static int g_ready_len;

static int g_lock_used[K_MAX_LOCKS];
static int g_lock_owner[K_MAX_LOCKS];
static int g_lock_q[K_MAX_LOCKS][K_MAX_THREADS];
static int g_lock_qlen[K_MAX_LOCKS];

static int g_cond_used[K_MAX_CONDS];
static int g_cond_q[K_MAX_CONDS][K_MAX_THREADS];
static int g_cond_qlen[K_MAX_CONDS];

/* Bitmask of threads blocked in k_join waiting for each tid. */
static unsigned int g_join_waiters[K_MAX_THREADS];

static void ready_push(int tid)
{
    g_ready[(g_ready_head + g_ready_len) % K_MAX_THREADS] = tid;
    g_ready_len++;
}

static int ready_pop(void)
{
    int t = g_ready[g_ready_head];
    g_ready_head = (g_ready_head + 1) % K_MAX_THREADS;
    g_ready_len--;
    return t;
}

static int lock_valid(int l)
{
    return l >= 0 && l < K_MAX_LOCKS && g_lock_used[l];
}

static int cond_valid(int c)
{
    return c >= 0 && c < K_MAX_CONDS && g_cond_used[c];
}

/*
 * Owner release path: hand the lock to the longest-waiting queued thread
 * (front of the lock queue), or leave it unowned. A condition waiter that
 * receives the lock gets cond_grants so its retried k_cond_wait returns 0;
 * a plain acquire waiter gets lock_grants for its retried k_lock_acquire.
 */
static void lock_handover(int l)
{
    if (g_lock_qlen[l] > 0) {
        int w = g_lock_q[l][0];
        int i;
        for (i = 1; i < g_lock_qlen[l]; i++)
            g_lock_q[l][i - 1] = g_lock_q[l][i];
        g_lock_qlen[l]--;
        g_lock_owner[l] = w;
        if (g_thr[w].wait_is_cond)
            g_thr[w].cond_grants |= (1u << l);
        else
            g_thr[w].lock_grants |= (1u << l);
        g_thr[w].wait_is_cond = 0;
        g_thr[w].state = K_READY;
        ready_push(w);
    } else {
        g_lock_owner[l] = K_TID_NONE;
    }
}

/*
 * Move the longest-waiting waiter of cond out of the condition queue.
 * If its lock is unowned it is handed over immediately; otherwise the
 * waiter goes to the front of that lock's queue (after any waiters
 * already moved by this signal/broadcast round, tracked in ins[]).
 */
static void cond_wake_one(int cond, int *ins)
{
    int w, l, i, pos;

    if (g_cond_qlen[cond] == 0)
        return;
    w = g_cond_q[cond][0];
    for (i = 1; i < g_cond_qlen[cond]; i++)
        g_cond_q[cond][i - 1] = g_cond_q[cond][i];
    g_cond_qlen[cond]--;

    l = g_thr[w].wait_lock;
    if (!lock_valid(l)) {
        g_thr[w].state = K_READY;
        ready_push(w);
        return;
    }
    if (g_lock_owner[l] == K_TID_NONE) {
        g_lock_owner[l] = w;
        g_thr[w].cond_grants |= (1u << l);
        g_thr[w].state = K_READY;
        ready_push(w);
    } else {
        pos = ins[l]++;
        for (i = g_lock_qlen[l]; i > pos; i--)
            g_lock_q[l][i] = g_lock_q[l][i - 1];
        g_lock_q[l][pos] = w;
        g_lock_qlen[l]++;
        g_thr[w].wait_is_cond = 1;
    }
}

void k_init(void)
{
    int i, j;

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_thr[i].fn = 0;
        g_thr[i].arg = 0;
        g_thr[i].state = K_UNUSED;
        g_thr[i].lock_grants = 0;
        g_thr[i].cond_grants = 0;
        g_thr[i].wait_lock = K_HANDLE_NONE;
        g_thr[i].wait_is_cond = 0;
        g_join_waiters[i] = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_lock_used[i] = 0;
        g_lock_owner[i] = K_TID_NONE;
        g_lock_qlen[i] = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_cond_used[i] = 0;
        g_cond_qlen[i] = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++)
        for (j = 0; j < K_MAX_THREADS; j++)
            g_cond_q[i][j] = 0;
    g_ready_head = 0;
    g_ready_len = 0;
    g_current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == 0)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++)
        if (g_thr[i].state == K_UNUSED || g_thr[i].state == K_EXITED)
            break;
    if (i == K_MAX_THREADS)
        return K_TID_NONE;
    g_thr[i].fn = fn;
    g_thr[i].arg = arg;
    g_thr[i].state = K_READY;
    g_thr[i].lock_grants = 0;
    g_thr[i].cond_grants = 0;
    g_thr[i].wait_lock = K_HANDLE_NONE;
    g_thr[i].wait_is_cond = 0;
    g_join_waiters[i] = 0;
    ready_push(i);
    return i;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    if (g_thr[tid].state == K_RUNNING)
        return K_READY;
    return g_thr[tid].state;
}

int k_current(void)
{
    return g_current;
}

int k_run(int max_steps)
{
    int steps = 0;

    if (max_steps < 0)
        return -1;
    while (steps < max_steps && g_ready_len > 0) {
        int t = ready_pop();
        g_current = t;
        g_thr[t].state = K_RUNNING;
        g_thr[t].fn(g_thr[t].arg);
        g_current = K_TID_NONE;
        steps++;
        /* A thread that merely returned (or yielded) goes to the back of
         * the READY queue; a blocked or exited one is not requeued. */
        if (g_thr[t].state == K_RUNNING) {
            g_thr[t].state = K_READY;
            ready_push(t);
        }
    }
    return steps;
}

void k_yield(void)
{
    /* Returning from the function already places the thread at the back
     * of the READY queue, which is exactly the documented effect. */
}

void k_exit(void)
{
    int t = g_current;
    int i;

    if (t == K_TID_NONE)
        return;
    g_thr[t].state = K_EXITED;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_join_waiters[t] & (1u << i)) {
            g_join_waiters[t] &= ~(1u << i);
            if (g_thr[i].state == K_BLOCKED) {
                g_thr[i].state = K_READY;
                ready_push(i);
            }
        }
    }
}

int k_join(int tid)
{
    int t = g_current;

    if (tid < 0 || tid >= K_MAX_THREADS || g_thr[tid].state == K_UNUSED ||
        tid == t)
        return -K_EINVAL;
    if (g_thr[tid].state == K_EXITED)
        return 0;
    if (t == K_TID_NONE)
        return K_PENDING;
    g_join_waiters[tid] |= (1u << t);
    g_thr[t].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++)
        if (!g_lock_used[i]) {
            g_lock_used[i] = 1;
            g_lock_owner[i] = K_TID_NONE;
            g_lock_qlen[i] = 0;
            return i;
        }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int t = g_current;

    if (!lock_valid(lock) || t == K_TID_NONE)
        return -K_EINVAL;
    if (g_lock_owner[lock] == t) {
        /* A retry after a pending handover completes; a plain recursive
         * acquire by the owner is rejected. */
        if (g_thr[t].lock_grants & (1u << lock)) {
            g_thr[t].lock_grants &= ~(1u << lock);
            return 0;
        }
        return -K_EINVAL;
    }
    if (g_lock_owner[lock] == K_TID_NONE) {
        g_lock_owner[lock] = t;
        return 0;
    }
    g_lock_q[lock][g_lock_qlen[lock]++] = t;
    g_thr[t].wait_is_cond = 0;
    g_thr[t].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int t = g_current;

    if (!lock_valid(lock))
        return -K_EINVAL;
    if (t == K_TID_NONE || g_lock_owner[lock] != t)
        return -K_EPERM;
    lock_handover(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_lock_owner[lock] != K_TID_NONE || g_lock_qlen[lock] > 0)
        return -K_EBUSY;
    g_lock_used[lock] = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return g_lock_owner[lock];
}

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++)
        if (!g_cond_used[i]) {
            g_cond_used[i] = 1;
            g_cond_qlen[i] = 0;
            return i;
        }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int t = g_current;

    if (!cond_valid(cond) || !lock_valid(lock) || t == K_TID_NONE)
        return -K_EINVAL;
    /* Retry after a completed handover: the caller already owns the lock. */
    if (g_thr[t].cond_grants & (1u << lock)) {
        g_thr[t].cond_grants &= ~(1u << lock);
        return 0;
    }
    if (g_lock_owner[lock] != t)
        return -K_EINVAL;
    g_cond_q[cond][g_cond_qlen[cond]++] = t;
    g_thr[t].wait_lock = lock;
    lock_handover(lock);
    g_thr[t].state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int ins[K_MAX_LOCKS] = {0};

    if (!cond_valid(cond))
        return 0;
    cond_wake_one(cond, ins);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int ins[K_MAX_LOCKS] = {0};

    if (!cond_valid(cond))
        return 0;
    while (g_cond_qlen[cond] > 0)
        cond_wake_one(cond, ins);
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (g_cond_qlen[cond] > 0)
        return -K_EBUSY;
    g_cond_used[cond] = 0;
    return 0;
}
