#include "kernel.h"

/* Pending-operation kinds recorded per thread so a retried blocking call can
 * tell whether it has completed or must block again. */
enum { P_NONE = 0, P_ACQ, P_WAIT, P_JOIN };

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    int in_ready;                    /* tid is currently in the READY queue */
    int pend;                        /* P_* : operation awaiting retry       */
    int pend_lock;                   /* lock handle for P_ACQ / P_WAIT       */
    int pend_cond;                   /* cond handle for P_WAIT               */
    int pend_tid;                    /* target tid for P_JOIN                */
    int join_q[K_MAX_THREADS];       /* tids blocked in k_join on this one   */
    int join_head;
    int join_count;
} kthread_t;

typedef struct {
    int used;
    int owner;                       /* tid or K_TID_NONE                    */
    int q[K_MAX_THREADS];            /* FIFO queue of blocked acquirers      */
    int head;
    int count;
} klock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];            /* FIFO queue of waiters                */
    int head;
    int count;
} kcond_t;

static kthread_t g_th[K_MAX_THREADS];
static klock_t   g_lk[K_MAX_LOCKS];
static kcond_t   g_cd[K_MAX_CONDS];
static int       g_rq[K_MAX_THREADS];
static int       g_rq_head;
static int       g_rq_count;
static int       g_cur = K_TID_NONE; /* tid being invoked, K_TID_NONE outside */

/* Fixed-size ring-buffer queue helpers. */
static int q_pop(int *q, int *head, int *count, int n)
{
    int v = q[*head];
    *head = (*head + 1) % n;
    (*count)--;
    return v;
}

static void q_push_back(int *q, int *head, int *count, int n, int v)
{
    q[(*head + *count) % n] = v;
    (*count)++;
}

static void q_push_front(int *q, int *head, int *count, int n, int v)
{
    *head = (*head + n - 1) % n;
    q[*head] = v;
    (*count)++;
}

/* READY queue: threads enter at the back, so the front is the one that has
 * been READY the longest (FIFO). */
static void ready_enqueue(int t)
{
    if (g_th[t].in_ready)
        return;
    q_push_back(g_rq, &g_rq_head, &g_rq_count, K_MAX_THREADS, t);
    g_th[t].in_ready = 1;
}

static int ready_dequeue(void)
{
    int t = q_pop(g_rq, &g_rq_head, &g_rq_count, K_MAX_THREADS);
    g_th[t].in_ready = 0;
    return t;
}

static void wake(int t)
{
    if (g_th[t].state != K_BLOCKED)
        return;
    g_th[t].state = K_READY;
    ready_enqueue(t);
}

/* Hand the lock to the longest-waiting queued thread, if the lock is free. */
static void lock_grant_next(int l)
{
    if (g_lk[l].owner != K_TID_NONE || g_lk[l].count == 0)
        return;
    g_lk[l].owner = q_pop(g_lk[l].q, &g_lk[l].head,
                          &g_lk[l].count, K_MAX_THREADS);
    wake(g_lk[l].owner);
}

static int lock_valid(int l)
{
    return l >= 0 && l < K_MAX_LOCKS && g_lk[l].used;
}

static int cond_valid(int c)
{
    return c >= 0 && c < K_MAX_CONDS && g_cd[c].used;
}

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_th[i].fn = (k_thread_fn)0;
        g_th[i].arg = (void *)0;
        g_th[i].state = K_UNUSED;
        g_th[i].in_ready = 0;
        g_th[i].pend = P_NONE;
        g_th[i].pend_lock = K_HANDLE_NONE;
        g_th[i].pend_cond = K_HANDLE_NONE;
        g_th[i].pend_tid = K_TID_NONE;
        g_th[i].join_head = 0;
        g_th[i].join_count = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_lk[i].used = 0;
        g_lk[i].owner = K_TID_NONE;
        g_lk[i].head = 0;
        g_lk[i].count = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_cd[i].used = 0;
        g_cd[i].head = 0;
        g_cd[i].count = 0;
    }
    g_rq_head = 0;
    g_rq_count = 0;
    g_cur = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == (k_thread_fn)0)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_th[i].state == K_UNUSED || g_th[i].state == K_EXITED)
            break;
    }
    if (i == K_MAX_THREADS)
        return K_TID_NONE;
    g_th[i].fn = fn;
    g_th[i].arg = arg;
    g_th[i].state = K_READY;
    g_th[i].in_ready = 0;
    g_th[i].pend = P_NONE;
    g_th[i].pend_lock = K_HANDLE_NONE;
    g_th[i].pend_cond = K_HANDLE_NONE;
    g_th[i].pend_tid = K_TID_NONE;
    g_th[i].join_head = 0;
    g_th[i].join_count = 0;
    ready_enqueue(i);
    return i;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return g_th[tid].state;
}

int k_current(void)
{
    return g_cur;
}

int k_run(int max_steps)
{
    int n = 0;

    if (max_steps < 0)
        return -1;
    while (n < max_steps && g_rq_count > 0) {
        int t = ready_dequeue();
        g_cur = t;
        g_th[t].fn(g_th[t].arg);
        g_cur = K_TID_NONE;
        n++;
        /* A thread that merely returned stays READY and goes to the back. */
        if (g_th[t].state == K_READY)
            ready_enqueue(t);
    }
    return n;
}

void k_yield(void)
{
    if (g_cur == K_TID_NONE)
        return;
    if (g_th[g_cur].state == K_READY)
        ready_enqueue(g_cur);
}

void k_exit(void)
{
    int t = g_cur;

    if (t == K_TID_NONE)
        return;
    g_th[t].state = K_EXITED;
    while (g_th[t].join_count > 0) {
        int j = q_pop(g_th[t].join_q, &g_th[t].join_head,
                      &g_th[t].join_count, K_MAX_THREADS);
        wake(j);
    }
}

int k_join(int tid)
{
    if (g_cur == K_TID_NONE)
        return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS || tid == g_cur)
        return -K_EINVAL;
    if (g_th[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (g_th[g_cur].pend == P_JOIN && g_th[g_cur].pend_tid == tid) {
        if (g_th[tid].state == K_EXITED) {
            g_th[g_cur].pend = P_NONE;
            g_th[g_cur].pend_tid = K_TID_NONE;
            return 0;
        }
        return K_PENDING;
    }
    if (g_th[tid].state == K_EXITED)
        return 0;
    q_push_back(g_th[tid].join_q, &g_th[tid].join_head,
                &g_th[tid].join_count, K_MAX_THREADS, g_cur);
    g_th[g_cur].state = K_BLOCKED;
    g_th[g_cur].pend = P_JOIN;
    g_th[g_cur].pend_tid = tid;
    return K_PENDING;
}

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_lk[i].used) {
            g_lk[i].used = 1;
            g_lk[i].owner = K_TID_NONE;
            g_lk[i].head = 0;
            g_lk[i].count = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_cur == K_TID_NONE)
        return -K_EINVAL;
    if (g_th[g_cur].pend == P_ACQ && g_th[g_cur].pend_lock == lock) {
        /* Retry of a blocked acquire: complete only once we own the lock. */
        if (g_lk[lock].owner == g_cur) {
            g_th[g_cur].pend = P_NONE;
            g_th[g_cur].pend_lock = K_HANDLE_NONE;
            return 0;
        }
        return K_PENDING;
    }
    if (g_lk[lock].owner == K_TID_NONE) {
        g_lk[lock].owner = g_cur;
        return 0;
    }
    q_push_back(g_lk[lock].q, &g_lk[lock].head,
                &g_lk[lock].count, K_MAX_THREADS, g_cur);
    g_th[g_cur].state = K_BLOCKED;
    g_th[g_cur].pend = P_ACQ;
    g_th[g_cur].pend_lock = lock;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_cur == K_TID_NONE)
        return -K_EPERM;
    if (g_lk[lock].owner != g_cur)
        return -K_EPERM;
    g_lk[lock].owner = K_TID_NONE;
    lock_grant_next(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_lk[lock].owner != K_TID_NONE || g_lk[lock].count > 0)
        return -K_EBUSY;
    g_lk[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return g_lk[lock].owner;
}

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_cd[i].used) {
            g_cd[i].used = 1;
            g_cd[i].head = 0;
            g_cd[i].count = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;
    if (g_cur == K_TID_NONE)
        return -K_EINVAL;
    if (g_th[g_cur].pend == P_WAIT &&
        g_th[g_cur].pend_cond == cond && g_th[g_cur].pend_lock == lock) {
        /* Retry: complete once the lock has been handed back to us. */
        if (g_lk[lock].owner == g_cur) {
            g_th[g_cur].pend = P_NONE;
            g_th[g_cur].pend_lock = K_HANDLE_NONE;
            g_th[g_cur].pend_cond = K_HANDLE_NONE;
            return 0;
        }
        return K_PENDING;
    }
    if (g_lk[lock].owner != g_cur)
        return -K_EINVAL;
    /* Release the lock (handing it to a waiter if any) and block on the cond. */
    g_lk[lock].owner = K_TID_NONE;
    lock_grant_next(lock);
    q_push_back(g_cd[cond].q, &g_cd[cond].head,
                &g_cd[cond].count, K_MAX_THREADS, g_cur);
    g_th[g_cur].state = K_BLOCKED;
    g_th[g_cur].pend = P_WAIT;
    g_th[g_cur].pend_lock = lock;
    g_th[g_cur].pend_cond = cond;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    if (!cond_valid(cond))
        return 0;
    if (g_cd[cond].count > 0) {
        int t = q_pop(g_cd[cond].q, &g_cd[cond].head,
                      &g_cd[cond].count, K_MAX_THREADS);
        int l = g_th[t].pend_lock;
        /* Move the longest-waiting waiter to the front of the lock queue so
         * it receives the lock as soon as it is released. */
        q_push_front(g_lk[l].q, &g_lk[l].head,
                     &g_lk[l].count, K_MAX_THREADS, t);
        lock_grant_next(l);
    }
    return 0;
}

int k_cond_broadcast(int cond)
{
    int tmp[K_MAX_CONDS];
    int n = 0;
    int i;

    if (!cond_valid(cond))
        return 0;
    while (g_cd[cond].count > 0) {
        int t = q_pop(g_cd[cond].q, &g_cd[cond].head,
                      &g_cd[cond].count, K_MAX_THREADS);
        if (n < K_MAX_CONDS)
            tmp[n++] = t;
    }
    /* Prepend in reverse so the FIFO order of the waiters is preserved at
     * the front of each lock queue. */
    for (i = n - 1; i >= 0; i--) {
        int t = tmp[i];
        int l = g_th[t].pend_lock;
        q_push_front(g_lk[l].q, &g_lk[l].head,
                     &g_lk[l].count, K_MAX_THREADS, t);
    }
    for (i = 0; i < K_MAX_LOCKS; i++)
        lock_grant_next(i);
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (g_cd[cond].count > 0)
        return -K_EBUSY;
    g_cd[cond].used = 0;
    return 0;
}
