#include "kernel.h"

#include <string.h>

/*
 * Deterministic cooperative kernel: all bookkeeping lives in fixed tables
 * below. No allocator, no threads, no signals.
 */

enum { PEND_NONE = 0, PEND_ACQUIRE, PEND_CWAIT, PEND_JOIN };

typedef struct {
    int state;            /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;
    int pending;          /* completion awaiting retry of the blocking call */
    int pend_lock;
    int pend_cond;
    int pend_target;
} kthread_t;

typedef struct {
    int used;
    int owner;            /* tid or K_HANDLE_NONE */
    int q[K_MAX_THREADS]; /* FIFO waiter tids (blocked on acquire or signalled) */
    int n;
} klock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS]; /* FIFO waiter tids */
    int n;
} kcond_t;

typedef struct {
    int waiter;
    int target;
} kjoinwait_t;

static kthread_t g_thr[K_MAX_THREADS];
static klock_t g_lock[K_MAX_LOCKS];
static kcond_t g_cond[K_MAX_CONDS];
static kjoinwait_t g_join[K_MAX_THREADS];
static int g_njoin;
static int g_ready[K_MAX_THREADS]; /* ring buffer of READY tids, FIFO */
static int g_rhead, g_nready;
static int g_current;              /* tid being invoked, or K_TID_NONE */

static void ready_push(int tid)
{
    g_ready[(g_rhead + g_nready) % K_MAX_THREADS] = tid;
    g_nready++;
}

static int ready_pop(void)
{
    int tid = g_ready[g_rhead];
    g_rhead = (g_rhead + 1) % K_MAX_THREADS;
    g_nready--;
    return tid;
}

static void q_push_back(int *q, int *n, int tid)
{
    q[(*n)++] = tid;
}

static int q_pop_front(int *q, int *n)
{
    int x = q[0];
    memmove(q, q + 1, (size_t)(*n - 1) * sizeof(int));
    (*n)--;
    return x;
}

static void q_push_front(int *q, int *n, int tid)
{
    memmove(q + 1, q, (size_t)(*n) * sizeof(int));
    q[0] = tid;
    (*n)++;
}

static int lock_valid(int lock)
{
    return lock >= 0 && lock < K_MAX_LOCKS && g_lock[lock].used;
}

static int cond_valid(int cond)
{
    return cond >= 0 && cond < K_MAX_CONDS && g_cond[cond].used;
}

/* Release ownership of `lock`, handing it to its longest-waiting queued
 * thread, if any. The woken thread becomes READY and, on its next invocation,
 * retries the blocking call, which then completes. */
static void lock_handover(int lock)
{
    klock_t *L = &g_lock[lock];
    if (L->n > 0) {
        int w = q_pop_front(L->q, &L->n);
        L->owner = w;
        g_thr[w].state = K_READY;
        ready_push(w);
    } else {
        L->owner = K_HANDLE_NONE;
    }
}

void k_init(void)
{
    memset(g_thr, 0, sizeof(g_thr));
    memset(g_lock, 0, sizeof(g_lock));
    memset(g_cond, 0, sizeof(g_cond));
    g_njoin = 0;
    g_rhead = 0;
    g_nready = 0;
    g_current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;
    if (fn == NULL)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_thr[i].state == K_UNUSED || g_thr[i].state == K_EXITED) {
            g_thr[i].state = K_READY;
            g_thr[i].fn = fn;
            g_thr[i].arg = arg;
            g_thr[i].pending = PEND_NONE;
            ready_push(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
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
    while (steps < max_steps && g_nready > 0) {
        int tid = ready_pop();
        kthread_t *t = &g_thr[tid];
        if (t->state != K_READY)
            continue;
        g_current = tid;
        t->fn(t->arg);
        g_current = K_TID_NONE;
        steps++;
        if (t->state == K_READY)
            ready_push(tid); /* plain return: back of the READY queue */
    }
    return steps;
}

void k_yield(void)
{
    /* Returning from the step function already requeues the caller at the
     * back of the READY queue, so there is nothing extra to do. */
}

void k_exit(void)
{
    int i;
    kthread_t *t;
    if (g_current == K_TID_NONE)
        return;
    t = &g_thr[g_current];
    t->state = K_EXITED;
    t->pending = PEND_NONE;
    for (i = 0; i < g_njoin; i++) {
        if (g_join[i].target == g_current) {
            int w = g_join[i].waiter;
            g_join[i] = g_join[g_njoin - 1];
            g_njoin--;
            i--;
            g_thr[w].state = K_READY;
            ready_push(w);
        }
    }
}

int k_join(int tid)
{
    kthread_t *t;
    if (g_current == K_TID_NONE)
        return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;
    if (tid == g_current)
        return -K_EINVAL;
    t = &g_thr[g_current];
    if (t->pending == PEND_JOIN && t->pend_target == tid) {
        t->pending = PEND_NONE;
        return 0;
    }
    if (g_thr[tid].state == K_EXITED)
        return 0;
    t->pending = PEND_JOIN;
    t->pend_target = tid;
    t->state = K_BLOCKED;
    g_join[g_njoin].waiter = g_current;
    g_join[g_njoin].target = tid;
    g_njoin++;
    return K_PENDING;
}

int k_lock_create(void)
{
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_lock[i].used) {
            g_lock[i].used = 1;
            g_lock[i].owner = K_HANDLE_NONE;
            g_lock[i].n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    kthread_t *t;
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_current == K_TID_NONE)
        return -K_EINVAL;
    t = &g_thr[g_current];
    if (t->pending == PEND_ACQUIRE && t->pend_lock == lock) {
        t->pending = PEND_NONE; /* granted while we were blocked */
        return 0;
    }
    if (g_lock[lock].owner == g_current)
        return 0; /* already owned */
    if (g_lock[lock].owner == K_HANDLE_NONE) {
        g_lock[lock].owner = g_current;
        return 0;
    }
    q_push_back(g_lock[lock].q, &g_lock[lock].n, g_current);
    t->pending = PEND_ACQUIRE;
    t->pend_lock = lock;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_lock[lock].owner != g_current)
        return -K_EPERM;
    lock_handover(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_lock[lock].owner != K_HANDLE_NONE || g_lock[lock].n > 0)
        return -K_EBUSY;
    g_lock[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return g_lock[lock].owner;
}

int k_cond_create(void)
{
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_cond[i].used) {
            g_cond[i].used = 1;
            g_cond[i].n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    kthread_t *t;
    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;
    if (g_current == K_TID_NONE)
        return -K_EINVAL;
    t = &g_thr[g_current];
    if (t->pending == PEND_CWAIT && t->pend_cond == cond &&
        t->pend_lock == lock) {
        t->pending = PEND_NONE; /* re-signalled and lock re-acquired */
        return 0;
    }
    if (g_lock[lock].owner != g_current)
        return -K_EPERM;
    q_push_back(g_cond[cond].q, &g_cond[cond].n, g_current);
    t->pending = PEND_CWAIT;
    t->pend_cond = cond;
    t->pend_lock = lock;
    t->state = K_BLOCKED;
    lock_handover(lock); /* release the lock, waking a queued waiter if any */
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int w, lock;
    if (!cond_valid(cond))
        return 0;
    if (g_cond[cond].n == 0)
        return 0;
    w = q_pop_front(g_cond[cond].q, &g_cond[cond].n);
    lock = g_thr[w].pend_lock;
    q_push_front(g_lock[lock].q, &g_lock[lock].n, w);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int batch[K_MAX_THREADS];
    int m, i;
    if (!cond_valid(cond))
        return 0;
    m = g_cond[cond].n;
    if (m == 0)
        return 0;
    for (i = 0; i < m; i++)
        batch[i] = q_pop_front(g_cond[cond].q, &g_cond[cond].n);
    /* Insert at the front of each waiter's lock queue in FIFO order:
     * inserting in reverse keeps same-lock waiters FIFO at the front. */
    for (i = m - 1; i >= 0; i--) {
        int lock = g_thr[batch[i]].pend_lock;
        q_push_front(g_lock[lock].q, &g_lock[lock].n, batch[i]);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (g_cond[cond].n > 0)
        return -K_EBUSY;
    g_cond[cond].used = 0;
    return 0;
}
