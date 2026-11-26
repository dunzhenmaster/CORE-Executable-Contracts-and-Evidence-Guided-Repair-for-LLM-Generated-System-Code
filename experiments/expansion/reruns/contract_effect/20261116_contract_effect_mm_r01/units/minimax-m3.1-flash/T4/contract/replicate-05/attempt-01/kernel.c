#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * Everything lives in fixed tables: no allocator, no threads, no atomics.
 * The caller drives the machine with k_run(); one step invokes one READY
 * thread function exactly once.
 *
 * Readiness is tracked with a monotonically increasing sequence number that
 * is stamped whenever a thread becomes READY.  The READY thread with the
 * smallest sequence number has been READY the longest, so it runs next; ties
 * are broken by the lower tid.
 */

#define KNONE K_TID_NONE

/* cw_mode values for a thread inside k_cond_wait(). */
#define CW_NONE 0 /* not waiting */
#define CW_QUEUED 1 /* queued on the condition variable */
#define CW_SIGNALED 2 /* signalled, waiting for the lock */

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state; /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    unsigned long seq; /* order of entering the READY state */
    int join_target; /* thread this one is blocked joining, or KNONE */
    int cw_cond; /* condition variable being waited on, or KNONE */
    int cw_lock; /* lock that must be held again, or KNONE */
    int cw_mode;
    int requeued; /* the current step already moved it to the back */
} k_thread;

typedef struct {
    int used;
    int owner; /* tid, or KNONE */
    int q[K_MAX_THREADS]; /* FIFO of waiters, q[0] is the head */
    int n;
} k_lock;

typedef struct {
    int used;
    int q[K_MAX_THREADS]; /* FIFO of waiters, q[0] is the oldest */
    int n;
} k_cond;

static k_thread g_th[K_MAX_THREADS];
static k_lock g_lk[K_MAX_LOCKS];
static k_cond g_cv[K_MAX_CONDS];

/* g_joiners[target] lists, in join order, the threads blocked joining target. */
static int g_joiners[K_MAX_THREADS][K_MAX_THREADS];
static int g_njoiners[K_MAX_THREADS];

static int g_current = K_TID_NONE;
static unsigned long g_seq;

static int in_step(void) { return g_current != K_TID_NONE; }

static void set_ready(int tid)
{
    g_th[tid].state = K_READY;
    g_th[tid].seq = ++g_seq;
}

/* ------------------------------------------------------------------ queues */

static int lock_contains(const k_lock *l, int tid)
{
    for (int i = 0; i < l->n; i++) {
        if (l->q[i] == tid) {
            return 1;
        }
    }
    return 0;
}

static void lock_push_front(k_lock *l, int tid)
{
    if (l->n >= K_MAX_THREADS) {
        return;
    }
    for (int i = l->n; i > 0; i--) {
        l->q[i] = l->q[i - 1];
    }
    l->q[0] = tid;
    l->n++;
}

static void lock_push_back(k_lock *l, int tid)
{
    if (l->n >= K_MAX_THREADS) {
        return;
    }
    l->q[l->n++] = tid;
}

static int lock_pop_front(k_lock *l)
{
    if (l->n == 0) {
        return KNONE;
    }
    int t = l->q[0];
    for (int i = 1; i < l->n; i++) {
        l->q[i - 1] = l->q[i];
    }
    l->n--;
    return t;
}

static void cond_push_back(k_cond *c, int tid)
{
    if (c->n >= K_MAX_THREADS) {
        return;
    }
    c->q[c->n++] = tid;
}

static int cond_pop_front(k_cond *c)
{
    if (c->n == 0) {
        return KNONE;
    }
    int t = c->q[0];
    for (int i = 1; i < c->n; i++) {
        c->q[i - 1] = c->q[i];
    }
    c->n--;
    return t;
}

/* ----------------------------------------------------------------- threads */

static int pick_ready(void)
{
    int best = -1;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (g_th[i].state != K_READY) {
            continue;
        }
        if (best < 0 || g_th[i].seq < g_th[best].seq ||
            (g_th[i].seq == g_th[best].seq && i < best)) {
            best = i;
        }
    }
    return best;
}

void k_init(void)
{
    for (int i = 0; i < K_MAX_THREADS; i++) {
        g_th[i].fn = NULL;
        g_th[i].arg = NULL;
        g_th[i].state = K_UNUSED;
        g_th[i].seq = 0;
        g_th[i].join_target = KNONE;
        g_th[i].cw_cond = KNONE;
        g_th[i].cw_lock = KNONE;
        g_th[i].cw_mode = CW_NONE;
        g_th[i].requeued = 0;
        g_njoiners[i] = 0;
        for (int j = 0; j < K_MAX_THREADS; j++) {
            g_joiners[i][j] = KNONE;
        }
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        g_lk[i].used = 0;
        g_lk[i].owner = KNONE;
        g_lk[i].n = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        g_cv[i].used = 0;
        g_cv[i].n = 0;
    }
    g_current = K_TID_NONE;
    g_seq = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    if (fn == NULL) {
        return K_TID_NONE;
    }
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (g_th[i].state == K_UNUSED || g_th[i].state == K_EXITED) {
            g_th[i].fn = fn;
            g_th[i].arg = arg;
            g_th[i].state = K_READY;
            g_th[i].seq = ++g_seq;
            g_th[i].join_target = KNONE;
            g_th[i].cw_cond = KNONE;
            g_th[i].cw_lock = KNONE;
            g_th[i].cw_mode = CW_NONE;
            g_th[i].requeued = 0;
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS) {
        return K_UNUSED;
    }
    return g_th[tid].state;
}

int k_current(void) { return g_current; }

int k_run(int max_steps)
{
    if (max_steps < 0) {
        return -1;
    }
    int steps = 0;
    while (steps < max_steps) {
        int t = pick_ready();
        if (t < 0) {
            break;
        }
        k_thread_fn fn = g_th[t].fn;
        void *arg = g_th[t].arg;
        g_th[t].requeued = 0;
        g_current = t;
        fn(arg);
        g_current = K_TID_NONE;
        steps++;
        if (g_th[t].state == K_READY && !g_th[t].requeued) {
            /* the function returned: go to the back of the READY queue */
            g_th[t].seq = ++g_seq;
        }
    }
    return steps;
}

void k_yield(void)
{
    if (!in_step()) {
        return;
    }
    int me = g_current;
    if (g_th[me].state != K_READY) {
        return;
    }
    g_th[me].seq = ++g_seq;
    g_th[me].requeued = 1;
}

void k_exit(void)
{
    if (!in_step()) {
        return;
    }
    int me = g_current;

    if (g_th[me].join_target >= 0) {
        int target = g_th[me].join_target;
        g_th[me].join_target = KNONE;
        for (int i = 0; i < g_njoiners[target]; i++) {
            if (g_joiners[target][i] == me) {
                for (int j = i + 1; j < g_njoiners[target]; j++) {
                    g_joiners[target][j - 1] = g_joiners[target][j];
                }
                g_njoiners[target]--;
                break;
            }
        }
    }
    g_th[me].cw_mode = CW_NONE;
    g_th[me].cw_cond = KNONE;
    g_th[me].cw_lock = KNONE;
    g_th[me].state = K_EXITED;

    /* wake everybody that was blocked joining this thread, in join order */
    for (int i = 0; i < g_njoiners[me]; i++) {
        int j = g_joiners[me][i];
        g_th[j].join_target = KNONE;
        set_ready(j);
    }
    g_njoiners[me] = 0;
}

int k_join(int tid)
{
    if (!in_step()) {
        return -K_EINVAL;
    }
    if (tid < 0 || tid >= K_MAX_THREADS) {
        return -K_EINVAL;
    }
    if (tid == g_current) {
        return -K_EINVAL;
    }
    if (g_th[tid].state == K_EXITED) {
        return 0;
    }
    if (g_th[tid].state == K_UNUSED) {
        return -K_EINVAL;
    }

    int me = g_current;
    if (g_th[me].join_target != tid) {
        g_th[me].join_target = tid;
        if (g_njoiners[tid] < K_MAX_THREADS) {
            g_joiners[tid][g_njoiners[tid]++] = me;
        }
    }
    g_th[me].state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------- locks */

int k_lock_create(void)
{
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_lk[i].used) {
            g_lk[i].used = 1;
            g_lk[i].owner = KNONE;
            g_lk[i].n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

/* Release the lock and hand ownership straight to the longest waiter. */
static void lock_release_internal(int lh)
{
    k_lock *l = &g_lk[lh];
    if (l->n > 0) {
        int t = lock_pop_front(l);
        l->owner = t;
        set_ready(t);
    } else {
        l->owner = KNONE;
    }
}

int k_lock_acquire(int lock)
{
    if (!in_step()) {
        return -K_EINVAL;
    }
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_lk[lock].used) {
        return -K_EINVAL;
    }
    k_lock *l = &g_lk[lock];
    int me = g_current;

    if (l->owner == me) {
        return 0; /* already ours */
    }
    if (l->owner == KNONE && l->n == 0) {
        l->owner = me;
        return 0;
    }
    /* held (or queued waiters present): never barge, queue up instead */
    if (!lock_contains(l, me)) {
        lock_push_back(l, me);
    }
    g_th[me].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!in_step()) {
        return -K_EINVAL;
    }
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_lk[lock].used) {
        return -K_EINVAL;
    }
    k_lock *l = &g_lk[lock];
    if (l->owner != g_current) {
        return -K_EPERM;
    }
    lock_release_internal(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_lk[lock].used) {
        return -K_EINVAL;
    }
    k_lock *l = &g_lk[lock];
    if (l->owner != KNONE || l->n > 0) {
        return -K_EBUSY;
    }
    l->used = 0;
    l->owner = KNONE;
    l->n = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_lk[lock].used) {
        return K_TID_NONE;
    }
    return g_lk[lock].owner;
}

/* ------------------------------------------------------ condition variables */

int k_cond_create(void)
{
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!g_cv[i].used) {
            g_cv[i].used = 1;
            g_cv[i].n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    if (!in_step()) {
        return -K_EINVAL;
    }
    if (cond < 0 || cond >= K_MAX_CONDS || !g_cv[cond].used) {
        return -K_EINVAL;
    }
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_lk[lock].used) {
        return -K_EINVAL;
    }
    int me = g_current;

    if (g_th[me].cw_mode != CW_NONE) {
        /* retry of a wait that is already in progress */
        if (g_th[me].cw_mode == CW_SIGNALED) {
            if (g_lk[lock].owner == me) {
                g_th[me].cw_mode = CW_NONE;
                g_th[me].cw_cond = KNONE;
                g_th[me].cw_lock = KNONE;
                return 0; /* the lock is held again */
            }
            if (!lock_contains(&g_lk[lock], me)) {
                lock_push_front(&g_lk[lock], me);
            }
        }
        g_th[me].state = K_BLOCKED;
        return K_PENDING;
    }

    /* first wait: the caller must own the lock */
    if (g_lk[lock].owner != me) {
        return -K_EINVAL;
    }

    cond_push_back(&g_cv[cond], me);
    g_th[me].cw_mode = CW_QUEUED;
    g_th[me].cw_cond = cond;
    g_th[me].cw_lock = lock;

    /* release the lock, handing it to the head of that lock's queue */
    lock_release_internal(lock);

    g_th[me].state = K_BLOCKED;
    return K_PENDING;
}

/* Move a signalled waiter to the front of its lock's queue (or give it the
 * lock outright when the lock is free). */
static void wake_cond_waiter(int t)
{
    int lh = g_th[t].cw_lock;
    k_lock *l = &g_lk[lh];
    g_th[t].cw_mode = CW_SIGNALED;
    if (l->owner == KNONE) {
        l->owner = t;
        set_ready(t);
    } else {
        lock_push_front(l, t);
    }
}

int k_cond_signal(int cond)
{
    if (cond < 0 || cond >= K_MAX_CONDS || !g_cv[cond].used) {
        return -K_EINVAL;
    }
    if (g_cv[cond].n == 0) {
        return 0; /* nothing to signal: the signal is not remembered */
    }
    int t = cond_pop_front(&g_cv[cond]);
    wake_cond_waiter(t);
    return 0;
}

int k_cond_broadcast(int cond)
{
    if (cond < 0 || cond >= K_MAX_CONDS || !g_cv[cond].used) {
        return -K_EINVAL;
    }
    int n = g_cv[cond].n;
    if (n == 0) {
        return 0;
    }
    int w[K_MAX_THREADS];
    for (int i = 0; i < n; i++) {
        w[i] = g_cv[cond].q[i];
    }
    g_cv[cond].n = 0;

    /* The oldest waiter of each lock takes a free lock; the remaining waiters
     * of that lock queue up in front, keeping their relative order. */
    for (int i = 0; i < n; i++) {
        int lh = g_th[w[i]].cw_lock;
        int first = 1;
        for (int j = 0; j < i; j++) {
            if (g_th[w[j]].cw_lock == lh) {
                first = 0;
                break;
            }
        }
        g_th[w[i]].cw_mode = CW_SIGNALED;
        if (first && g_lk[lh].owner == KNONE) {
            g_lk[lh].owner = w[i];
            set_ready(w[i]);
        }
    }
    /* insert the waiters that did not get the lock, latest first so that the
     * relative FIFO order inside the lock queue is preserved */
    for (int i = n - 1; i >= 0; i--) {
        int lh = g_th[w[i]].cw_lock;
        if (g_lk[lh].owner == w[i]) {
            continue; /* this one owns the lock now */
        }
        lock_push_front(&g_lk[lh], w[i]);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (cond < 0 || cond >= K_MAX_CONDS || !g_cv[cond].used) {
        return -K_EINVAL;
    }
    if (g_cv[cond].n > 0) {
        return -K_EBUSY;
    }
    g_cv[cond].used = 0;
    g_cv[cond].n = 0;
    return 0;
}
