#include "kernel.h"

/*
 * Deterministic cooperative kernel: fixed tables, static state, no allocator,
 * no threads, no signals. See kernel.h for the model and policy.
 */

#define Q_CAP K_MAX_THREADS

typedef struct {
    int used;
    k_thread_fn fn;
    void *arg;
    int state;
    int cw_lock;     /* lock of an in-flight k_cond_wait, or -1 */
    int cw_cond;     /* cond of an in-flight k_cond_wait, or -1 */
    int cw_granted;  /* the lock has been handed to this waiter */
    int join_target; /* tid this thread is blocked joining on, or -1 */
} thread_t;

static thread_t g_threads[K_MAX_THREADS];

typedef struct {
    int tid;
    unsigned long seq; /* enqueue order: lower runs first */
} qent_t;

typedef struct {
    int n;
    qent_t e[Q_CAP];
} rqueue_t;

static rqueue_t g_ready;

typedef struct {
    int n;
    int t[Q_CAP];
} iqueue_t;

typedef struct {
    int used;
    int owner;       /* tid or K_HANDLE_NONE... owner is a tid */
    iqueue_t waiters; /* FIFO of tids blocked in k_lock_acquire */
    int cond_refs;   /* cond waiters currently holding a reference */
} lock_t;

static lock_t g_locks[K_MAX_LOCKS];

typedef struct {
    int used;
    iqueue_t waiters; /* FIFO of tids blocked in k_cond_wait */
} cond_t;

static cond_t g_conds[K_MAX_CONDS];

static int g_cur = K_TID_NONE;
static unsigned long g_seq;
static int g_yielded;

/* ---- ready queue (ordered by seq, ties by lower tid) ---- */

static void ready_push(int tid)
{
    g_ready.e[g_ready.n].tid = tid;
    g_ready.e[g_ready.n].seq = g_seq++;
    g_ready.n++;
}

static int ready_pop_front(void)
{
    /* find min (seq, tid) */
    int best = 0;
    int i;
    for (i = 1; i < g_ready.n; i++) {
        if (g_ready.e[i].seq < g_ready.e[best].seq ||
            (g_ready.e[i].seq == g_ready.e[best].seq &&
             g_ready.e[i].tid < g_ready.e[best].tid)) {
            best = i;
        }
    }
    {
        int tid = g_ready.e[best].tid;
        int j;
        for (j = best; j < g_ready.n - 1; j++) {
            g_ready.e[j] = g_ready.e[j + 1];
        }
        g_ready.n--;
        return tid;
    }
}

/* ---- plain int FIFO queues ---- */

static int iq_empty(const iqueue_t *q) { return q->n == 0; }

static void iq_push_back(iqueue_t *q, int v) { q->t[q->n++] = v; }

static int iq_pop_front(iqueue_t *q)
{
    int v = q->t[0];
    int i;
    for (i = 0; i < q->n - 1; i++) {
        q->t[i] = q->t[i + 1];
    }
    q->n--;
    return v;
}

static void iq_push_front(iqueue_t *q, int v)
{
    int i;
    for (i = q->n; i > 0; i--) {
        q->t[i] = q->t[i - 1];
    }
    q->t[0] = v;
    q->n++;
}

/* ---- lock helpers ---- */

/* Hand the lock to the longest-waiting queued thread, if it is free. */
static void lock_hand_off(int l)
{
    lock_t *lk = &g_locks[l];
    if (lk->owner == K_TID_NONE && !iq_empty(&lk->waiters)) {
        int w = iq_pop_front(&lk->waiters);
        lk->owner = w;
        if (g_threads[w].cw_cond != K_HANDLE_NONE) {
            g_threads[w].cw_granted = 1; /* its k_cond_wait will return 0 */
        }
        g_threads[w].state = K_READY;
        ready_push(w);
    }
}

/* ---- kernel API ---- */

void k_init(void)
{
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].used = 0;
        g_threads[i].fn = (k_thread_fn)0;
        g_threads[i].arg = (void *)0;
        g_threads[i].state = K_UNUSED;
        g_threads[i].cw_lock = K_HANDLE_NONE;
        g_threads[i].cw_cond = K_HANDLE_NONE;
        g_threads[i].cw_granted = 0;
        g_threads[i].join_target = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].waiters.n = 0;
        g_locks[i].cond_refs = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].waiters.n = 0;
    }
    g_ready.n = 0;
    g_cur = K_TID_NONE;
    g_seq = 0;
    g_yielded = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;
    if (fn == (k_thread_fn)0) {
        return K_TID_NONE;
    }
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (!g_threads[i].used || g_threads[i].state == K_EXITED) {
            g_threads[i].used = 1;
            g_threads[i].fn = fn;
            g_threads[i].arg = arg;
            g_threads[i].state = K_READY;
            g_threads[i].cw_lock = K_HANDLE_NONE;
            g_threads[i].cw_cond = K_HANDLE_NONE;
            g_threads[i].cw_granted = 0;
            g_threads[i].join_target = K_TID_NONE;
            ready_push(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS || !g_threads[tid].used) {
        return K_UNUSED;
    }
    return g_threads[tid].state;
}

int k_current(void)
{
    return g_cur;
}

int k_run(int max_steps)
{
    int steps = 0;
    if (max_steps < 0) {
        return -1;
    }
    while (steps < max_steps && g_ready.n > 0) {
        int tid = ready_pop_front();
        thread_t *t = &g_threads[tid];
        g_cur = tid;
        g_yielded = 0;
        t->fn(t->arg);
        g_cur = K_TID_NONE;
        if (t->state == K_READY && !g_yielded) {
            ready_push(tid); /* back of the queue */
        }
        steps++;
    }
    return steps;
}

void k_yield(void)
{
    if (g_cur == K_TID_NONE) {
        return;
    }
    if (g_threads[g_cur].state == K_READY) {
        ready_push(g_cur);
        g_yielded = 1;
    }
}

void k_exit(void)
{
    int i;
    thread_t *t;
    if (g_cur == K_TID_NONE) {
        return;
    }
    t = &g_threads[g_cur];
    t->state = K_EXITED;
    /* unblock joiners: they retry k_join, see EXITED and return 0 */
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].used && g_threads[i].state == K_BLOCKED &&
            g_threads[i].join_target == g_cur) {
            g_threads[i].join_target = K_TID_NONE;
            g_threads[i].state = K_READY;
            ready_push(i);
        }
    }
}

int k_join(int tid)
{
    thread_t *me;
    if (g_cur == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (tid < 0 || tid >= K_MAX_THREADS || !g_threads[tid].used ||
        tid == g_cur) {
        return -K_EINVAL;
    }
    if (g_threads[tid].state == K_EXITED) {
        return 0;
    }
    me = &g_threads[g_cur];
    me->join_target = tid;
    me->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void)
{
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].waiters.n = 0;
            g_locks[i].cond_refs = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    lock_t *lk;
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used) {
        return -K_EINVAL;
    }
    if (g_cur == K_TID_NONE) {
        return -K_EINVAL;
    }
    lk = &g_locks[lock];
    if (lk->owner == g_cur) {
        return 0;
    }
    if (lk->owner == K_TID_NONE) {
        lk->owner = g_cur;
        return 0;
    }
    iq_push_back(&lk->waiters, g_cur);
    g_threads[g_cur].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    lock_t *lk;
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used) {
        return -K_EINVAL;
    }
    if (g_cur == K_TID_NONE) {
        return -K_EPERM;
    }
    lk = &g_locks[lock];
    if (lk->owner != g_cur) {
        return -K_EPERM;
    }
    lk->owner = K_TID_NONE;
    lock_hand_off(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    lock_t *lk;
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used) {
        return -K_EINVAL;
    }
    lk = &g_locks[lock];
    if (lk->owner != K_TID_NONE || !iq_empty(&lk->waiters) ||
        lk->cond_refs > 0) {
        return -K_EBUSY;
    }
    lk->used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used) {
        return K_TID_NONE;
    }
    return g_locks[lock].owner;
}

int k_cond_create(void)
{
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].waiters.n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    thread_t *me;
    cond_t *cd;
    lock_t *lk;
    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used ||
        lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used) {
        return -K_EINVAL;
    }
    if (g_cur == K_TID_NONE) {
        return -K_EINVAL;
    }
    me = &g_threads[g_cur];
    if (me->cw_granted) {
        /* the kernel handed us the lock while we were blocked */
        me->cw_granted = 0;
        me->cw_cond = K_HANDLE_NONE;
        me->cw_lock = K_HANDLE_NONE;
        return 0;
    }
    if (g_locks[lock].owner != g_cur) {
        return -K_EINVAL;
    }
    cd = &g_conds[cond];
    lk = &g_locks[lock];
    me->cw_lock = lock;
    me->cw_cond = cond;
    lk->cond_refs++;
    /* release the lock: hand it to the longest-waiting acquirer, if any */
    lk->owner = K_TID_NONE;
    lock_hand_off(lock);
    /* block on the condition */
    iq_push_back(&cd->waiters, g_cur);
    me->state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int tid, lock;
    thread_t *w;
    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used) {
        return 0; /* no waiter: nothing to do */
    }
    if (iq_empty(&g_conds[cond].waiters)) {
        return 0;
    }
    tid = iq_pop_front(&g_conds[cond].waiters);
    w = &g_threads[tid];
    lock = w->cw_lock;
    g_locks[lock].cond_refs--;
    /* move the waiter to the front of its lock's queue */
    iq_push_front(&g_locks[lock].waiters, tid);
    /* it becomes READY as soon as the lock is released (or is free now) */
    lock_hand_off(lock);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int n, i;
    int tids[Q_CAP];
    int locks_of[Q_CAP];
    cond_t *cd;
    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used) {
        return 0;
    }
    cd = &g_conds[cond];
    n = cd->waiters.n;
    if (n == 0) {
        return 0;
    }
    /* detach waiters in FIFO order */
    for (i = 0; i < n; i++) {
        tids[i] = cd->waiters.t[i];
        locks_of[i] = g_threads[tids[i]].cw_lock;
        g_locks[locks_of[i]].cond_refs--;
    }
    cd->waiters.n = 0;
    /* push to the front of each lock's queue, preserving FIFO order */
    for (i = n - 1; i >= 0; i--) {
        iq_push_front(&g_locks[locks_of[i]].waiters, tids[i]);
    }
    /* grant any locks that are free, front waiter first */
    for (i = 0; i < n; i++) {
        lock_hand_off(locks_of[i]);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used) {
        return -K_EINVAL;
    }
    if (!iq_empty(&g_conds[cond].waiters)) {
        return -K_EBUSY;
    }
    g_conds[cond].used = 0;
    return 0;
}
