#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * Everything lives in fixed static tables; no allocator, no threads, no
 * signals, no atomics.
 *
 * Threads that are K_READY are ordered by their ready_seq stamp (the sequence
 * number assigned when they last entered the READY state): the smallest stamp
 * runs first, which gives FIFO order, with ties broken by the lower tid.
 */

#define WK_NONE 0 /* not waiting */
#define WK_LOCK 1 /* blocked on a lock's waiter queue */
#define WK_COND 2 /* blocked on a condition variable */
#define WK_JOIN 3 /* blocked on a join */

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
    unsigned long ready_seq; /* age stamp; smaller == older == runs earlier */
    int wait_kind;
    int wait_obj;    /* lock handle, cond handle, or joined tid */
    int wait_lock;   /* for WK_COND: the lock it was released from */
    int granted_lock;/* lock just handed to us, pending k_lock_acquire retry */
    int granted_cond;/* cond whose k_cond_wait is being resumed */
    int join_ready;  /* a pending k_join has completed */
    int join_target;
} kthread;

typedef struct {
    int used;
    int owner; /* tid or K_TID_NONE */
    int q[K_MAX_THREADS];
    int qn;
} klock;

typedef struct {
    int used;
    int q[K_MAX_THREADS];
    int qn;
} kcond;

static kthread g_threads[K_MAX_THREADS];
static klock g_locks[K_MAX_LOCKS];
static kcond g_conds[K_MAX_CONDS];
static unsigned long g_seq;
static int g_current = K_TID_NONE;

/* ---------------------------------------------------------------- queues */

static void q_push_back(int *q, int *qn, int v)
{
    if (*qn >= K_MAX_THREADS) {
        return;
    }
    q[*qn] = v;
    (*qn)++;
}

static int q_pop_front(int *q, int *qn)
{
    int v = q[0];
    int i;

    for (i = 1; i < *qn; i++) {
        q[i - 1] = q[i];
    }
    (*qn)--;
    return v;
}

static void q_push_front(int *q, int *qn, int v)
{
    int i;

    if (*qn >= K_MAX_THREADS) {
        return;
    }
    for (i = *qn; i > 0; i--) {
        q[i] = q[i - 1];
    }
    q[0] = v;
    (*qn)++;
}

/* ------------------------------------------------------------- validation */

static int lock_valid(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && g_locks[h].used;
}

static int cond_valid(int h)
{
    return h >= 0 && h < K_MAX_CONDS && g_conds[h].used;
}

static int tid_valid(int tid)
{
    return tid >= 0 && tid < K_MAX_THREADS;
}

/* ------------------------------------------------------------- scheduling */

static int pick_next(void)
{
    int best = K_TID_NONE;
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state != K_READY) {
            continue;
        }
        if (best == K_TID_NONE ||
            g_threads[i].ready_seq < g_threads[best].ready_seq) {
            best = i;
        }
    }
    return best;
}

static void make_ready(int tid)
{
    g_threads[tid].state = K_READY;
    g_threads[tid].ready_seq = ++g_seq;
}

/* Hand ownership of `lk` to thread `w` and wake it. */
static void grant_lock(int lk, int w)
{
    kthread *t = &g_threads[w];

    g_locks[lk].owner = w;
    if (t->wait_kind == WK_COND) {
        t->granted_cond = t->wait_obj;
    } else {
        t->granted_lock = lk;
    }
    t->wait_kind = WK_NONE;
    make_ready(w);
}

/* Give a just-released lock to the longest-waiting queued thread, if any. */
static void lock_handoff(int lk)
{
    if (g_locks[lk].qn > 0) {
        int w = q_pop_front(g_locks[lk].q, &g_locks[lk].qn);
        grant_lock(lk, w);
    } else {
        g_locks[lk].owner = K_TID_NONE;
    }
}

/* ------------------------------------------------------------- public API */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i] = (kthread){0};
        g_threads[i].state = K_UNUSED;
        g_threads[i].wait_kind = WK_NONE;
        g_threads[i].wait_obj = K_TID_NONE;
        g_threads[i].wait_lock = K_HANDLE_NONE;
        g_threads[i].granted_lock = K_HANDLE_NONE;
        g_threads[i].granted_cond = K_HANDLE_NONE;
        g_threads[i].join_ready = 0;
        g_threads[i].join_target = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i] = (klock){0};
        g_locks[i].owner = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i] = (kcond){0};
    }
    g_seq = 0;
    g_current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == NULL) {
        return K_TID_NONE;
    }
    for (i = 0; i < K_MAX_THREADS; i++) {
        kthread *t;

        if (g_threads[i].state != K_UNUSED && g_threads[i].state != K_EXITED) {
            continue;
        }
        t = &g_threads[i];
        *t = (kthread){0};
        t->state = K_READY;
        t->fn = fn;
        t->arg = arg;
        t->wait_kind = WK_NONE;
        t->wait_obj = K_TID_NONE;
        t->wait_lock = K_HANDLE_NONE;
        t->granted_lock = K_HANDLE_NONE;
        t->granted_cond = K_HANDLE_NONE;
        t->join_ready = 0;
        t->join_target = K_TID_NONE;
        t->ready_seq = ++g_seq;
        return i;
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (!tid_valid(tid)) {
        return K_UNUSED;
    }
    return g_threads[tid].state;
}

int k_current(void)
{
    return g_current;
}

int k_run(int max_steps)
{
    int steps = 0;

    if (max_steps < 0) {
        return -1;
    }
    while (steps < max_steps) {
        int tid = pick_next();
        k_thread_fn fn;
        void *arg;

        if (tid == K_TID_NONE) {
            break;
        }
        fn = g_threads[tid].fn;
        arg = g_threads[tid].arg;

        g_current = tid;
        fn(arg);
        g_current = K_TID_NONE;
        steps++;

        /* If the function simply returned (or yielded), the thread goes to
         * the back of the READY queue. Blocking/exit set another state. */
        if (g_threads[tid].state == K_READY) {
            g_threads[tid].ready_seq = ++g_seq;
        }
    }
    return steps;
}

void k_yield(void)
{
    if (g_current == K_TID_NONE) {
        return;
    }
    if (g_threads[g_current].state == K_READY) {
        g_threads[g_current].ready_seq = ++g_seq;
    }
}

void k_exit(void)
{
    int self;
    int i;

    if (g_current == K_TID_NONE) {
        return;
    }
    self = g_current;
    g_threads[self].state = K_EXITED;
    g_threads[self].wait_kind = WK_NONE;

    for (i = 0; i < K_MAX_THREADS; i++) {
        kthread *t = &g_threads[i];

        if (t->state == K_BLOCKED && t->wait_kind == WK_JOIN &&
            t->wait_obj == self) {
            t->wait_kind = WK_NONE;
            t->join_ready = 1;
            t->join_target = self;
            make_ready(i);
        }
    }
}

int k_join(int tid)
{
    kthread *t;

    if (g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (!tid_valid(tid) || tid == g_current) {
        return -K_EINVAL;
    }
    t = &g_threads[g_current];

    if (t->join_ready && t->join_target == tid) {
        t->join_ready = 0;
        return 0;
    }
    if (g_threads[tid].state == K_UNUSED) {
        return -K_EINVAL;
    }
    if (g_threads[tid].state == K_EXITED) {
        return 0;
    }
    t->wait_kind = WK_JOIN;
    t->wait_obj = tid;
    t->state = K_BLOCKED;
    return K_PENDING;
}

/* ----------------------------------------------------------------- locks */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used) {
            g_locks[i] = (klock){0};
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    klock *l;
    kthread *t;

    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    l = &g_locks[lock];
    t = &g_threads[g_current];

    if (l->owner == g_current) {
        if (t->granted_lock == lock) {
            /* We were handed this lock: the pending acquire completes. */
            t->granted_lock = K_HANDLE_NONE;
            return 0;
        }
        /* Not reentrant. */
        return -K_EINVAL;
    }
    if (l->owner == K_TID_NONE) {
        l->owner = g_current;
        return 0;
    }
    q_push_back(l->q, &l->qn, g_current);
    t->wait_kind = WK_LOCK;
    t->wait_obj = lock;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (g_current == K_TID_NONE || g_locks[lock].owner != g_current) {
        return -K_EPERM;
    }
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (g_locks[lock].owner != K_TID_NONE || g_locks[lock].qn > 0) {
        return -K_EBUSY;
    }
    g_locks[lock] = (klock){0};
    g_locks[lock].owner = K_TID_NONE;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock)) {
        return K_TID_NONE;
    }
    return g_locks[lock].owner;
}

/* --------------------------------------------------------- condition vars */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i] = (kcond){0};
            g_conds[i].used = 1;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    kthread *t;

    if (g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (!cond_valid(cond) || !lock_valid(lock)) {
        return -K_EINVAL;
    }
    t = &g_threads[g_current];

    if (t->granted_cond == cond && g_locks[lock].owner == g_current) {
        /* Signalled and already owns the lock again: the wait completes. */
        t->granted_cond = K_HANDLE_NONE;
        return 0;
    }
    if (g_locks[lock].owner != g_current) {
        return -K_EINVAL;
    }

    /* Release the lock (handing it on if somebody is queued) and block. */
    lock_handoff(lock);
    q_push_back(g_conds[cond].q, &g_conds[cond].qn, g_current);
    t->wait_kind = WK_COND;
    t->wait_obj = cond;
    t->wait_lock = lock;
    t->state = K_BLOCKED;
    return K_PENDING;
}

/* Move a condition waiter to the front of its lock's queue and, if the lock
 * has become free, hand ownership over at once. */
static void cond_release_waiter(int w)
{
    int lk = g_threads[w].wait_lock;

    if (!lock_valid(lk)) {
        /* Defensive: the lock disappeared; wake the waiter without it. */
        g_threads[w].wait_kind = WK_NONE;
        make_ready(w);
        return;
    }
    q_push_front(g_locks[lk].q, &g_locks[lk].qn, w);
    if (g_locks[lk].owner == K_TID_NONE && g_locks[lk].qn > 0) {
        int g = q_pop_front(g_locks[lk].q, &g_locks[lk].qn);
        grant_lock(lk, g);
    }
}

int k_cond_signal(int cond)
{
    int w;

    if (!cond_valid(cond) || g_conds[cond].qn == 0) {
        return 0;
    }
    w = q_pop_front(g_conds[cond].q, &g_conds[cond].qn);
    cond_release_waiter(w);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int i;

    if (!cond_valid(cond) || g_conds[cond].qn == 0) {
        return 0;
    }
    /* Move every waiter, preserving FIFO order: walking backwards and pushing
     * each to the front of its lock queue leaves the original order. */
    for (i = g_conds[cond].qn - 1; i >= 0; i--) {
        cond_release_waiter(g_conds[cond].q[i]);
    }
    g_conds[cond].qn = 0;
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond)) {
        return -K_EINVAL;
    }
    if (g_conds[cond].qn > 0) {
        return -K_EBUSY;
    }
    g_conds[cond] = (kcond){0};
    return 0;
}
