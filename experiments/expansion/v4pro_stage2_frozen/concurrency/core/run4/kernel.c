#include "kernel.h"

/*
 * Deterministic cooperative kernel (single-file implementation).
 *
 * No real concurrency, no system allocator, no threads, no signals, no
 * atomics: the caller drives the system with k_run(), and every piece of
 * bookkeeping lives in the fixed tables below (or in this module's own
 * static variables).
 */

/* ------------------------------------------------------------------ threads */

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;                 /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    int join_q[K_MAX_THREADS]; /* tids blocked in k_join(this tid), FIFO    */
    int join_n;
    int pending_cond;          /* cond that woke us up, or K_HANDLE_NONE    */
    int wait_lock;             /* lock we sleep on while in a cond queue    */
} kt_thread;

typedef struct {
    int in_use;
    int owner;                 /* tid or K_TID_NONE                         */
    int wait_q[K_MAX_THREADS]; /* FIFO waiters                              */
    int wait_n;
} kt_lock;

typedef struct {
    int in_use;
    int wait_q[K_MAX_THREADS]; /* FIFO waiters                              */
    int wait_n;
} kt_cond;

static kt_thread g_thr[K_MAX_THREADS];
static kt_lock g_lock[K_MAX_LOCKS];
static kt_cond g_cond[K_MAX_CONDS];

static int g_ready_q[K_MAX_THREADS]; /* ring buffer: FIFO of READY tids     */
static int g_ready_head;
static int g_ready_cnt;

static int g_in_step; /* non-zero while a thread function is being invoked  */
static int g_cur;     /* tid being invoked, K_TID_NONE otherwise            */

/* ------------------------------------------------------------- queue utils */

static void q_push_back(int *q, int *n, int v)
{
    q[*n] = v;
    (*n)++;
}

static void q_push_front(int *q, int *n, int v)
{
    int i;
    for (i = *n; i > 0; i--) q[i] = q[i - 1];
    q[0] = v;
    (*n)++;
}

static int q_pop_front(int *q, int *n)
{
    int i, v = q[0];
    for (i = 1; i < *n; i++) q[i - 1] = q[i];
    (*n)--;
    return v;
}

static int q_contains(const int *q, int n, int v)
{
    int i;
    for (i = 0; i < n; i++)
        if (q[i] == v) return 1;
    return 0;
}

static void q_remove(int *q, int *n, int v)
{
    int i, w = 0;
    for (i = 0; i < *n; i++)
        if (q[i] != v) q[w++] = q[i];
    *n = w;
}

static void ready_push(int tid)
{
    g_ready_q[(g_ready_head + g_ready_cnt) % K_MAX_THREADS] = tid;
    g_ready_cnt++;
}

static int ready_pop(void)
{
    int t = g_ready_q[g_ready_head];
    g_ready_head = (g_ready_head + 1) % K_MAX_THREADS;
    g_ready_cnt--;
    return t;
}

static int lock_valid(int l)
{
    return l >= 0 && l < K_MAX_LOCKS && g_lock[l].in_use;
}

static int cond_valid(int c)
{
    return c >= 0 && c < K_MAX_CONDS && g_cond[c].in_use;
}

/* ----------------------------------------------------------- thread calls */

void k_init(void)
{
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        g_thr[i].fn = NULL;
        g_thr[i].arg = NULL;
        g_thr[i].state = K_UNUSED;
        g_thr[i].join_n = 0;
        g_thr[i].pending_cond = K_HANDLE_NONE;
        g_thr[i].wait_lock = K_HANDLE_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_lock[i].in_use = 0;
        g_lock[i].owner = K_TID_NONE;
        g_lock[i].wait_n = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_cond[i].in_use = 0;
        g_cond[i].wait_n = 0;
    }
    g_ready_head = 0;
    g_ready_cnt = 0;
    g_in_step = 0;
    g_cur = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;
    if (fn == NULL) return K_TID_NONE;
    /* The slot of an exited thread is reusable: take the first UNUSED or
       EXITED slot. */
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_thr[i].state == K_UNUSED || g_thr[i].state == K_EXITED) {
            g_thr[i].fn = fn;
            g_thr[i].arg = arg;
            g_thr[i].state = K_READY;
            g_thr[i].join_n = 0;
            g_thr[i].pending_cond = K_HANDLE_NONE;
            g_thr[i].wait_lock = K_HANDLE_NONE;
            ready_push(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return g_thr[tid].state;
}

int k_current(void)
{
    return g_in_step ? g_cur : K_TID_NONE;
}

int k_run(int max_steps)
{
    int steps = 0;
    if (max_steps < 0) return -1;
    /* One step invokes one READY thread's function once. Stops when no
       thread is READY (blocked threads can only be unblocked by READY
       threads). */
    while (steps < max_steps && g_ready_cnt > 0) {
        int tid = ready_pop(); /* READY longest wins; FIFO order            */
        g_in_step = 1;
        g_cur = tid;
        g_thr[tid].fn(g_thr[tid].arg);
        g_in_step = 0;
        g_cur = K_TID_NONE;
        /* A thread that simply returned stays READY and goes to the back of
           the READY queue; a blocked or exited thread is not re-queued.    */
        if (g_thr[tid].state == K_READY) ready_push(tid);
        steps++;
    }
    return steps;
}

void k_yield(void)
{
    /* Outside a step: no effect. Inside a step, the caller stays READY and
       goes to the back of the READY queue -- which is exactly what happens
       when the thread function returns at the end of this step. */
    if (!g_in_step || g_cur == K_TID_NONE) return;
}

void k_exit(void)
{
    int i, n, tid;
    if (!g_in_step || g_cur == K_TID_NONE) return; /* outside a step: no effect */
    tid = g_cur;
    /* Leave no trace of the caller in any wait queue. */
    for (i = 0; i < K_MAX_LOCKS; i++)
        if (g_lock[i].in_use) q_remove(g_lock[i].wait_q, &g_lock[i].wait_n, tid);
    for (i = 0; i < K_MAX_CONDS; i++)
        if (g_cond[i].in_use) q_remove(g_cond[i].wait_q, &g_cond[i].wait_n, tid);
    for (i = 0; i < K_MAX_THREADS; i++)
        q_remove(g_thr[i].join_q, &g_thr[i].join_n, tid);
    /* Wake every thread blocked in k_join(tid), in join order. */
    n = g_thr[tid].join_n;
    for (i = 0; i < n; i++) {
        int j = g_thr[tid].join_q[i];
        g_thr[j].state = K_READY;
        ready_push(j);
    }
    g_thr[tid].join_n = 0;
    g_thr[tid].pending_cond = K_HANDLE_NONE;
    g_thr[tid].wait_lock = K_HANDLE_NONE;
    g_thr[tid].state = K_EXITED;
}

int k_join(int tid)
{
    if (!g_in_step) return -K_EINVAL; /* join needs step context            */
    if (tid < 0 || tid >= K_MAX_THREADS) return -K_EINVAL;
    if (g_thr[tid].state == K_UNUSED) return -K_EINVAL; /* unknown tid      */
    if (tid == g_cur) return -K_EINVAL;                 /* join itself      */
    if (g_thr[tid].state == K_EXITED) return 0;         /* already done     */
    if (!q_contains(g_thr[tid].join_q, g_thr[tid].join_n, g_cur))
        q_push_back(g_thr[tid].join_q, &g_thr[tid].join_n, g_cur);
    g_thr[g_cur].state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ locks */

int k_lock_create(void)
{
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_lock[i].in_use) {
            g_lock[i].in_use = 1;
            g_lock[i].owner = K_TID_NONE;
            g_lock[i].wait_n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    if (!g_in_step) return -K_EINVAL; /* acquire needs step context         */
    if (!lock_valid(lock)) return -K_EINVAL;
    if (g_lock[lock].owner == g_cur) return 0; /* already (re)holds it      */
    if (g_lock[lock].owner == K_TID_NONE) {    /* free: take it right away  */
        g_lock[lock].owner = g_cur;
        return 0;
    }
    /* Held by someone else: join the FIFO wait queue (never twice). */
    if (!q_contains(g_lock[lock].wait_q, g_lock[lock].wait_n, g_cur))
        q_push_back(g_lock[lock].wait_q, &g_lock[lock].wait_n, g_cur);
    g_thr[g_cur].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!g_in_step) return -K_EINVAL; /* release needs step context         */
    if (!lock_valid(lock)) return -K_EINVAL;
    if (g_lock[lock].owner != g_cur) return -K_EPERM; /* not the owner      */
    g_lock[lock].owner = K_TID_NONE;
    /* Hand ownership directly to the longest waiter, if any: the woken
       thread becomes READY and its retried acquire returns 0. */
    if (g_lock[lock].wait_n > 0) {
        int w = q_pop_front(g_lock[lock].wait_q, &g_lock[lock].wait_n);
        g_lock[lock].owner = w;
        g_thr[w].state = K_READY;
        ready_push(w);
    }
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock)) return -K_EINVAL;
    if (g_lock[lock].owner != K_TID_NONE || g_lock[lock].wait_n > 0)
        return -K_EBUSY; /* owned or has waiters: state unchanged          */
    g_lock[lock].in_use = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock)) return K_TID_NONE;
    return g_lock[lock].owner;
}

/* ------------------------------------------------------------------ conds */

int k_cond_create(void)
{
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_cond[i].in_use) {
            g_cond[i].in_use = 1;
            g_cond[i].wait_n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    if (!g_in_step) return -K_EINVAL; /* cond_wait needs step context       */
    if (!cond_valid(cond) || !lock_valid(lock)) return -K_EINVAL;
    if (g_lock[lock].owner != g_cur) return -K_EINVAL; /* must own the lock */
    if (g_thr[g_cur].pending_cond == cond) {
        /* Woken up and handed the lock back: the wait completes holding
           the lock. */
        g_thr[g_cur].pending_cond = K_HANDLE_NONE;
        return 0;
    }
    /* First wait: join the cond's FIFO queue, then release the lock (with
       the normal hand-over to its longest waiter), then block. */
    if (!q_contains(g_cond[cond].wait_q, g_cond[cond].wait_n, g_cur))
        q_push_back(g_cond[cond].wait_q, &g_cond[cond].wait_n, g_cur);
    g_thr[g_cur].pending_cond = K_HANDLE_NONE;
    g_thr[g_cur].wait_lock = lock;
    g_lock[lock].owner = K_TID_NONE;
    if (g_lock[lock].wait_n > 0) {
        int w = q_pop_front(g_lock[lock].wait_q, &g_lock[lock].wait_n);
        g_lock[lock].owner = w;
        g_thr[w].state = K_READY;
        ready_push(w);
    }
    g_thr[g_cur].state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int w, L;
    if (!cond_valid(cond)) return -K_EINVAL;
    if (g_cond[cond].wait_n == 0) return 0; /* nothing happens, not remembered */
    /* Move the longest-waiting waiter to the FRONT of its lock's wait
       queue. It stays K_BLOCKED until it owns the lock; if the lock is
       free, it takes ownership right away and becomes READY. */
    w = q_pop_front(g_cond[cond].wait_q, &g_cond[cond].wait_n);
    L = g_thr[w].wait_lock;
    g_thr[w].wait_lock = K_HANDLE_NONE;
    g_thr[w].pending_cond = cond;
    if (lock_valid(L)) {
        if (g_lock[L].owner == K_TID_NONE) {
            g_lock[L].owner = w;
            g_thr[w].state = K_READY;
            ready_push(w);
        } else {
            q_push_front(g_lock[L].wait_q, &g_lock[L].wait_n, w);
        }
    } else {
        /* The lock vanished (destroyed while the waiter slept): the wakeup
           must not be lost. */
        g_thr[w].state = K_READY;
        ready_push(w);
    }
    return 0;
}

int k_cond_broadcast(int cond)
{
    int ws[K_MAX_THREADS];
    int n, i, w, L;
    if (!cond_valid(cond)) return -K_EINVAL;
    n = g_cond[cond].wait_n;
    if (n == 0) return 0;
    for (i = 0; i < n; i++) ws[i] = g_cond[cond].wait_q[i];
    g_cond[cond].wait_n = 0;
    /* Move every waiter to the front of its lock's wait queue, keeping
       their relative order: push in reverse FIFO order so the first waiter
       ends up first. */
    for (i = n - 1; i >= 0; i--) {
        w = ws[i];
        L = g_thr[w].wait_lock;
        g_thr[w].pending_cond = cond;
        if (lock_valid(L))
            q_push_front(g_lock[L].wait_q, &g_lock[L].wait_n, w);
    }
    /* In FIFO order: a waiter whose lock is free takes ownership right away
       and becomes READY (only the front one per lock); the rest stay
       BLOCKED in the lock's queue -- a later-woken waiter can never get the
       lock first. */
    for (i = 0; i < n; i++) {
        w = ws[i];
        L = g_thr[w].wait_lock;
        g_thr[w].wait_lock = K_HANDLE_NONE;
        if (lock_valid(L) && g_lock[L].owner == K_TID_NONE) {
            int f = q_pop_front(g_lock[L].wait_q, &g_lock[L].wait_n);
            g_lock[L].owner = f;
            g_thr[f].state = K_READY;
            ready_push(f);
        } else if (!lock_valid(L)) {
            g_thr[w].state = K_READY;
            ready_push(w);
        }
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond)) return -K_EINVAL;
    if (g_cond[cond].wait_n > 0) return -K_EBUSY; /* waiters queued         */
    g_cond[cond].in_use = 0;
    return 0;
}
