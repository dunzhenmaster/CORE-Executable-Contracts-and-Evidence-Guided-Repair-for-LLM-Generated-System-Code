/*
 * Deterministic cooperative kernel.
 *
 * No system allocator, no threads, no signals: every piece of bookkeeping lives
 * in the fixed tables below. One scheduling step invokes exactly one READY
 * thread function exactly once; the selection follows FIFO of the moment a
 * thread became READY (ties broken by the lower thread id).
 */

#include "kernel.h"

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
    int in_ready;               /* present in the READY set */
    unsigned long long stamp;   /* logical time at which it became READY */
    int wait_cond;              /* cond queue it currently sits in, or -1 */
    int resumed_cond;           /* cond whose wait completed, not yet returned */
    int join_target;            /* tid it is blocked joining, or -1 */
} thread_slot;

typedef struct {
    int used;
    int owner;
    int wait[K_MAX_THREADS];    /* FIFO of tids waiting to acquire */
    int nwait;
} lock_slot;

typedef struct {
    int used;
    int waiter[K_MAX_THREADS];  /* FIFO of tids waiting on this cond */
    int wlock[K_MAX_THREADS];   /* lock each waiter waits with */
    int nwait;
} cond_slot;

static thread_slot g_threads[K_MAX_THREADS];
static lock_slot   g_locks[K_MAX_LOCKS];
static cond_slot   g_conds[K_MAX_CONDS];

/* Threads blocked in k_join(target), in the order they entered the join. */
static int g_join_wait[K_MAX_THREADS][K_MAX_THREADS];
static int g_join_nwait[K_MAX_THREADS];

static int g_current = K_TID_NONE;
static unsigned long long g_clock;

static int lock_valid(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && g_locks[h].used;
}

static int cond_valid(int h)
{
    return h >= 0 && h < K_MAX_CONDS && g_conds[h].used;
}

static int in_step(void)
{
    return g_current != K_TID_NONE;
}

/* Mark a thread READY and place it at the back of the READY order. */
static void ready_push(int t)
{
    if (t < 0 || t >= K_MAX_THREADS) return;
    if (g_threads[t].in_ready) return;
    g_threads[t].in_ready = 1;
    g_threads[t].stamp = ++g_clock;
}

/* Pick the READY thread that has been READY the longest (lowest tid on ties). */
static int ready_pop(void)
{
    int t, best = K_TID_NONE;
    for (t = 0; t < K_MAX_THREADS; t++) {
        if (!g_threads[t].in_ready) continue;
        if (best == K_TID_NONE) { best = t; continue; }
        if (g_threads[t].stamp < g_threads[best].stamp) { best = t; continue; }
        if (g_threads[t].stamp == g_threads[best].stamp && t < best) best = t;
    }
    if (best != K_TID_NONE) g_threads[best].in_ready = 0;
    return best;
}

static int lock_queue_has(const lock_slot *lk, int t)
{
    int i;
    for (i = 0; i < lk->nwait; i++)
        if (lk->wait[i] == t) return 1;
    return 0;
}

/* Hand the lock to the head of its queue; with an empty queue it becomes free. */
static void lock_handoff(int h)
{
    lock_slot *lk = &g_locks[h];
    int i, t;
    if (lk->nwait <= 0) {
        lk->owner = K_TID_NONE;
        return;
    }
    t = lk->wait[0];
    for (i = 1; i < lk->nwait; i++) lk->wait[i - 1] = lk->wait[i];
    lk->nwait--;
    lk->owner = t;
    g_threads[t].state = K_READY;
    ready_push(t);
}

/* Insert t at the front of the lock's wait queue (no duplicates). */
static void lock_push_front(int h, int t)
{
    lock_slot *lk = &g_locks[h];
    int i;
    if (lock_queue_has(lk, t)) return;
    if (lk->nwait >= K_MAX_THREADS) return;
    for (i = lk->nwait; i > 0; i--) lk->wait[i] = lk->wait[i - 1];
    lk->wait[0] = t;
    lk->nwait++;
}

/* Prepend a group of tids (in the given order) to the front of a lock queue. */
static void lock_prepend_batch(int h, const int *group, int n)
{
    lock_slot *lk = &g_locks[h];
    int i;
    if (n <= 0) return;
    if (n > K_MAX_THREADS - lk->nwait) n = K_MAX_THREADS - lk->nwait;
    if (n <= 0) return;
    /* drop duplicates already queued */
    {
        int tmp[K_MAX_THREADS];
        int k = 0;
        for (i = 0; i < n; i++)
            if (!lock_queue_has(lk, group[i])) tmp[k++] = group[i];
        /* shift the existing entries to the right */
        for (i = lk->nwait - 1; i >= 0; i--) lk->wait[i + k] = lk->wait[i];
        for (i = 0; i < k; i++) lk->wait[i] = tmp[i];
        lk->nwait += k;
    }
}

void k_init(void)
{
    int i, j;
    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].state = K_UNUSED;
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_threads[i].in_ready = 0;
        g_threads[i].stamp = 0;
        g_threads[i].wait_cond = K_HANDLE_NONE;
        g_threads[i].resumed_cond = K_HANDLE_NONE;
        g_threads[i].join_target = K_TID_NONE;
        g_join_nwait[i] = 0;
        for (j = 0; j < K_MAX_THREADS; j++) g_join_wait[i][j] = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].nwait = 0;
        for (j = 0; j < K_MAX_THREADS; j++) g_locks[i].wait[j] = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].nwait = 0;
        for (j = 0; j < K_MAX_THREADS; j++) {
            g_conds[i].waiter[j] = K_TID_NONE;
            g_conds[i].wlock[j] = K_HANDLE_NONE;
        }
    }
    g_current = K_TID_NONE;
    g_clock = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int t;
    if (fn == NULL) return K_TID_NONE;
    for (t = 0; t < K_MAX_THREADS; t++) {
        if (g_threads[t].state == K_UNUSED || g_threads[t].state == K_EXITED) break;
    }
    if (t >= K_MAX_THREADS) return K_TID_NONE;

    g_threads[t].fn = fn;
    g_threads[t].arg = arg;
    g_threads[t].in_ready = 0;
    g_threads[t].wait_cond = K_HANDLE_NONE;
    g_threads[t].resumed_cond = K_HANDLE_NONE;
    g_threads[t].join_target = K_TID_NONE;
    g_threads[t].state = K_READY;
    g_join_nwait[t] = 0;
    ready_push(t);
    return t;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return g_threads[tid].state;
}

int k_current(void)
{
    return g_current;
}

int k_run(int max_steps)
{
    int steps = 0;
    int saved = g_current;

    if (max_steps < 0) return -1;

    while (steps < max_steps) {
        int t = ready_pop();
        if (t == K_TID_NONE) break;
        g_current = t;
        if (g_threads[t].fn != NULL) g_threads[t].fn(g_threads[t].arg);
        g_current = K_TID_NONE;
        if (g_threads[t].state == K_READY) {
            ready_push(t);
        } else {
            g_threads[t].in_ready = 0;
        }
        steps++;
    }
    g_current = saved;
    return steps;
}

void k_yield(void)
{
    int t = g_current;
    if (t == K_TID_NONE) return;
    if (g_threads[t].state != K_READY) return;
    /* Re-entering the READY order at the back; the step still finishes. */
    g_threads[t].in_ready = 1;
    g_threads[t].stamp = ++g_clock;
}

void k_exit(void)
{
    int t = g_current;
    int i;

    if (t == K_TID_NONE) return;

    g_threads[t].state = K_EXITED;
    g_threads[t].in_ready = 0;
    g_threads[t].wait_cond = K_HANDLE_NONE;
    g_threads[t].resumed_cond = K_HANDLE_NONE;

    /* Wake every thread blocked joining us, in the order they entered k_join. */
    for (i = 0; i < g_join_nwait[t]; i++) {
        int w = g_join_wait[t][i];
        if (w < 0 || w >= K_MAX_THREADS) continue;
        if (g_threads[w].join_target == t) g_threads[w].join_target = K_TID_NONE;
        if (g_threads[w].state == K_BLOCKED) {
            g_threads[w].state = K_READY;
            ready_push(w);
        }
    }
    g_join_nwait[t] = 0;
    g_threads[t].join_target = K_TID_NONE;
}

int k_join(int tid)
{
    int t = g_current;
    int i;

    if (!in_step()) return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS) return -K_EINVAL;
    if (tid == t) return -K_EINVAL;
    if (g_threads[tid].state == K_UNUSED) return -K_EINVAL;
    if (g_threads[tid].state == K_EXITED) return 0;

    /* Still running or blocked: wait for it. Do not queue twice. */
    if (g_threads[t].join_target == tid) return K_PENDING;
    if (g_join_nwait[tid] < K_MAX_THREADS) {
        for (i = 0; i < g_join_nwait[tid]; i++)
            if (g_join_wait[tid][i] == t) return K_PENDING;
        g_join_wait[tid][g_join_nwait[tid]++] = t;
    }
    g_threads[t].join_target = tid;
    g_threads[t].state = K_BLOCKED;
    g_threads[t].in_ready = 0;
    return K_PENDING;
}

/* ------------------------------------------------------------------ locks */

int k_lock_create(void)
{
    int h;
    for (h = 0; h < K_MAX_LOCKS; h++) {
        if (!g_locks[h].used) {
            g_locks[h].used = 1;
            g_locks[h].owner = K_TID_NONE;
            g_locks[h].nwait = 0;
            return h;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    lock_slot *lk;
    int t;

    if (!in_step()) return -K_EINVAL;
    if (!lock_valid(lock)) return -K_EINVAL;

    t = g_current;
    lk = &g_locks[lock];

    if (lk->owner == t) return 0;               /* retry after a hand-off */
    if (lk->owner == K_TID_NONE) {              /* free: take it at once */
        lk->owner = t;
        return 0;
    }
    /* Held by someone else: queue FIFO, never twice. */
    if (!lock_queue_has(lk, t)) {
        if (lk->nwait >= K_MAX_THREADS) return -K_EINVAL;
        lk->wait[lk->nwait++] = t;
    }
    g_threads[t].state = K_BLOCKED;
    g_threads[t].in_ready = 0;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    lock_slot *lk;
    int t;

    if (!in_step()) return -K_EINVAL;
    if (!lock_valid(lock)) return -K_EINVAL;

    t = g_current;
    lk = &g_locks[lock];
    if (lk->owner != t) return -K_EPERM;        /* not the owner: unchanged */

    lock_handoff(lock);                         /* direct hand-off to queue head */
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock)) return -K_EINVAL;
    if (g_locks[lock].owner != K_TID_NONE || g_locks[lock].nwait > 0) return -K_EBUSY;
    g_locks[lock].used = 0;
    g_locks[lock].owner = K_TID_NONE;
    g_locks[lock].nwait = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock)) return K_TID_NONE;
    return g_locks[lock].owner;
}

/* ------------------------------------------------------- condition variables */

int k_cond_create(void)
{
    int h, j;
    for (h = 0; h < K_MAX_CONDS; h++) {
        if (!g_conds[h].used) {
            g_conds[h].used = 1;
            g_conds[h].nwait = 0;
            for (j = 0; j < K_MAX_THREADS; j++) {
                g_conds[h].waiter[j] = K_TID_NONE;
                g_conds[h].wlock[j] = K_HANDLE_NONE;
            }
            return h;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    cond_slot *cd;
    int t;

    if (!in_step()) return -K_EINVAL;
    if (!cond_valid(cond) || !lock_valid(lock)) return -K_EINVAL;

    t = g_current;

    /* Retry of a wait that a signal/broadcast already completed: it owns the
     * lock again, so the wait is done. */
    if (g_threads[t].resumed_cond == cond) {
        g_threads[t].resumed_cond = K_HANDLE_NONE;
        return 0;
    }
    /* Otherwise the caller must hold the lock. */
    if (g_locks[lock].owner != t) return -K_EINVAL;

    cd = &g_conds[cond];
    if (cd->nwait < K_MAX_THREADS) {
        cd->waiter[cd->nwait] = t;
        cd->wlock[cd->nwait] = lock;
        cd->nwait++;
    }
    g_threads[t].wait_cond = cond;
    g_threads[t].state = K_BLOCKED;
    g_threads[t].in_ready = 0;
    /* Release the lock exactly as k_lock_release would: direct hand-off. */
    lock_handoff(lock);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    cond_slot *cd;
    int t, lock, i;

    if (!cond_valid(cond)) return -K_EINVAL;
    cd = &g_conds[cond];
    if (cd->nwait <= 0) return 0;               /* nobody waiting: no memory */

    t = cd->waiter[0];
    lock = cd->wlock[0];
    for (i = 1; i < cd->nwait; i++) {
        cd->waiter[i - 1] = cd->waiter[i];
        cd->wlock[i - 1] = cd->wlock[i];
    }
    cd->nwait--;

    g_threads[t].wait_cond = K_HANDLE_NONE;
    g_threads[t].resumed_cond = cond;
    if (!lock_valid(lock)) {
        /* The lock was destroyed while this thread only sat on the cond queue.
         * There is nothing to queue on, but the wakeup must not be lost. */
        g_threads[t].state = K_READY;
        ready_push(t);
        return 0;
    }
    lock_push_front(lock, t);
    if (g_locks[lock].owner == K_TID_NONE) lock_handoff(lock);
    return 0;
}

int k_cond_broadcast(int cond)
{
    cond_slot *cd;
    int tmp_t[K_MAX_THREADS];
    int tmp_l[K_MAX_THREADS];
    int n, i, l;

    if (!cond_valid(cond)) return -K_EINVAL;
    cd = &g_conds[cond];
    n = cd->nwait;
    if (n <= 0) return 0;

    for (i = 0; i < n; i++) {
        tmp_t[i] = cd->waiter[i];
        tmp_l[i] = cd->wlock[i];
    }
    cd->nwait = 0;
    for (i = 0; i < n; i++) {
        if (tmp_t[i] < 0 || tmp_t[i] >= K_MAX_THREADS) continue;
        g_threads[tmp_t[i]].wait_cond = K_HANDLE_NONE;
        g_threads[tmp_t[i]].resumed_cond = cond;
        if (!lock_valid(tmp_l[i])) {
            /* Lock destroyed while waiting: wake it, never lose the wakeup. */
            g_threads[tmp_t[i]].state = K_READY;
            ready_push(tmp_t[i]);
            tmp_t[i] = K_TID_NONE;
        }
    }

    /* Move everyone to the front of their lock's queue, keeping FIFO order. */
    for (l = 0; l < K_MAX_LOCKS; l++) {
        int group[K_MAX_THREADS];
        int k = 0;
        if (!lock_valid(l)) continue;
        for (i = 0; i < n; i++) {
            if (tmp_l[i] == l && tmp_t[i] >= 0 && tmp_t[i] < K_MAX_THREADS)
                group[k++] = tmp_t[i];
        }
        if (k == 0) continue;
        lock_prepend_batch(l, group, k);
        /* Only the head may take a free lock; the rest stay BLOCKED. */
        if (g_locks[l].owner == K_TID_NONE && g_locks[l].nwait > 0) lock_handoff(l);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond)) return -K_EINVAL;
    if (g_conds[cond].nwait > 0) return -K_EBUSY;
    g_conds[cond].used = 0;
    g_conds[cond].nwait = 0;
    return 0;
}
