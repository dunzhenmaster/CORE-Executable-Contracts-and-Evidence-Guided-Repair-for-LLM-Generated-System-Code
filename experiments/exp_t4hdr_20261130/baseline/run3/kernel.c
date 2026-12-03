/* Deterministic cooperative kernel.
 *
 * All bookkeeping lives in the fixed tables below; no allocation, no real
 * concurrency, no signals.
 */

#include "kernel.h"

#include <string.h>

/* Why a blocked thread is blocked. */
#define BK_NONE 0
#define BK_LOCK 1 /* waiting for ownership of a lock */
#define BK_COND 2 /* parked on a condition variable */
#define BK_JOIN 3 /* waiting for another thread to exit */

typedef struct {
    int state;          /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;
    unsigned long tick; /* age of READY status; smaller is older */
    int bk;             /* block reason, BK_* */
    int b_lock;         /* lock handle this thread is blocked on */
    int b_cond;         /* condition waited on; kept until wait returns 0 */
    int in_lockq;       /* enqueued in the lock's wait queue */
    int join_tid;       /* target of a pending k_join */
    int join_ok;        /* target exited while we were joining */
} kthread;

typedef struct {
    int used;
    int owner;              /* tid or K_TID_NONE */
    int q[K_MAX_THREADS];   /* FIFO queue of threads waiting for ownership */
    int qn;
} klock;

typedef struct {
    int used;
    int q[K_MAX_THREADS];   /* FIFO queue of waiters */
    int qn;
} kcond;

static kthread g_threads[K_MAX_THREADS];
static klock g_locks[K_MAX_LOCKS];
static kcond g_conds[K_MAX_CONDS];

static int g_current = K_TID_NONE;
static unsigned long g_tick = 0;

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static int lock_valid(int h) {
    return h >= 0 && h < K_MAX_LOCKS && g_locks[h].used != 0;
}

static int cond_valid(int h) {
    return h >= 0 && h < K_MAX_CONDS && g_conds[h].used != 0;
}

static int tid_valid(int t) {
    return t >= 0 && t < K_MAX_THREADS;
}

static void thread_reset(kthread *t) {
    t->state = K_UNUSED;
    t->fn = NULL;
    t->arg = NULL;
    t->tick = 0;
    t->bk = BK_NONE;
    t->b_lock = K_HANDLE_NONE;
    t->b_cond = K_HANDLE_NONE;
    t->in_lockq = 0;
    t->join_tid = K_TID_NONE;
    t->join_ok = 0;
}

static void make_ready(int tid) {
    kthread *t = &g_threads[tid];
    t->state = K_READY;
    t->tick = ++g_tick;
}

/* ---- lock queue primitives ---- */

static void lockq_push_tail(klock *l, int tid) {
    if (l->qn < K_MAX_THREADS) {
        l->q[l->qn++] = tid;
    }
}

static void lockq_push_front(klock *l, int tid) {
    int i;
    if (l->qn >= K_MAX_THREADS) {
        return;
    }
    for (i = l->qn; i > 0; --i) {
        l->q[i] = l->q[i - 1];
    }
    l->q[0] = tid;
    l->qn++;
}

static int lockq_pop_front(klock *l) {
    int tid, i;
    tid = l->q[0];
    for (i = 1; i < l->qn; ++i) {
        l->q[i - 1] = l->q[i];
    }
    l->qn--;
    return tid;
}

static void lockq_remove(klock *l, int tid) {
    int i, j;
    for (i = 0; i < l->qn; ++i) {
        if (l->q[i] == tid) {
            for (j = i + 1; j < l->qn; ++j) {
                l->q[j - 1] = l->q[j];
            }
            l->qn--;
            return;
        }
    }
}

/* ---- condition queue primitives ---- */

static void condq_push_tail(kcond *c, int tid) {
    if (c->qn < K_MAX_THREADS) {
        c->q[c->qn++] = tid;
    }
}

static int condq_pop_front(kcond *c) {
    int tid, i;
    tid = c->q[0];
    for (i = 1; i < c->qn; ++i) {
        c->q[i - 1] = c->q[i];
    }
    c->qn--;
    return tid;
}

/* Hand ownership of `l` to `tid` and wake it.  The thread stays responsible
 * for finalising its pending blocking call when it is invoked again. */
static void grant_owner(klock *l, int tid) {
    kthread *t = &g_threads[tid];

    l->owner = tid;
    t->in_lockq = 0;
    t->bk = BK_NONE;
    /* b_cond is deliberately preserved: a woken condition waiter must still
     * see that its k_cond_wait() has to return 0 once it owns the lock. */
    make_ready(tid);
}

/* Give the lock away (or leave it free) after the owner let go of it. */
static void release_lock(klock *l) {
    if (l->qn > 0) {
        grant_owner(l, lockq_pop_front(l));
    } else {
        l->owner = K_TID_NONE;
    }
}

/* Move the front condition waiter to the front of its lock's queue. */
static void cond_to_lock(kcond *c) {
    int tid = condq_pop_front(c);
    kthread *t = &g_threads[tid];

    if (!lock_valid(t->b_lock)) {
        return;
    }
    lockq_push_front(&g_locks[t->b_lock], tid);
    t->in_lockq = 1;
    t->bk = BK_LOCK;
}

/* If the lock is free, let its longest-waiting thread take it. */
static void lock_settle(klock *l) {
    if (l->owner == K_TID_NONE && l->qn > 0) {
        grant_owner(l, lockq_pop_front(l));
    }
}

/* ------------------------------------------------------------------ */
/* scheduling                                                          */
/* ------------------------------------------------------------------ */

void k_init(void) {
    int i;

    memset(g_threads, 0, sizeof(g_threads));
    memset(g_locks, 0, sizeof(g_locks));
    memset(g_conds, 0, sizeof(g_conds));

    for (i = 0; i < K_MAX_THREADS; ++i) {
        thread_reset(&g_threads[i]);
    }
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].qn = 0;
    }
    for (i = 0; i < K_MAX_CONDS; ++i) {
        g_conds[i].used = 0;
        g_conds[i].qn = 0;
    }

    g_current = K_TID_NONE;
    g_tick = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int i;

    if (fn == NULL) {
        return K_TID_NONE;
    }
    for (i = 0; i < K_MAX_THREADS; ++i) {
        if (g_threads[i].state == K_UNUSED || g_threads[i].state == K_EXITED) {
            thread_reset(&g_threads[i]);
            g_threads[i].fn = fn;
            g_threads[i].arg = arg;
            make_ready(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (!tid_valid(tid)) {
        return K_UNUSED;
    }
    return g_threads[tid].state;
}

int k_current(void) {
    return g_current;
}

/* Oldest READY thread wins; equal ages break on the lower tid. */
static int pick_ready(void) {
    int i, best = K_TID_NONE;
    unsigned long best_tick = 0;

    for (i = 0; i < K_MAX_THREADS; ++i) {
        if (g_threads[i].state != K_READY) {
            continue;
        }
        if (best == K_TID_NONE || g_threads[i].tick < best_tick) {
            best = i;
            best_tick = g_threads[i].tick;
        }
    }
    return best;
}

int k_run(int max_steps) {
    int steps = 0;

    if (max_steps < 0) {
        return -1;
    }

    while (steps < max_steps) {
        int tid = pick_ready();
        kthread *t;

        if (tid == K_TID_NONE) {
            break;
        }
        t = &g_threads[tid];
        g_current = tid;
        t->fn(t->arg);
        g_current = K_TID_NONE;

        /* Still runnable: it goes to the back of the queue. */
        if (t->state == K_READY) {
            t->tick = ++g_tick;
        }
        steps++;
    }
    return steps;
}

void k_yield(void) {
    int tid = g_current;
    kthread *t;

    if (tid == K_TID_NONE) {
        return;
    }
    t = &g_threads[tid];
    if (t->state == K_READY) {
        t->tick = ++g_tick;
    }
}

void k_exit(void) {
    int tid = g_current;
    int i;

    if (tid == K_TID_NONE) {
        return;
    }
    g_threads[tid].state = K_EXITED;
    g_threads[tid].bk = BK_NONE;
    g_threads[tid].join_tid = K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; ++i) {
        if (g_threads[i].state == K_BLOCKED && g_threads[i].bk == BK_JOIN &&
            g_threads[i].join_tid == tid) {
            g_threads[i].join_tid = K_TID_NONE;
            g_threads[i].bk = BK_NONE;
            g_threads[i].join_ok = 1; /* latch, in case the slot is reused */
            make_ready(i);
        }
    }
}

int k_join(int tid) {
    int me = g_current;
    kthread *t;

    if (me == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (g_threads[me].join_ok) {
        /* Retry after the target exited. */
        g_threads[me].join_ok = 0;
        g_threads[me].bk = BK_NONE;
        return 0;
    }
    if (!tid_valid(tid) || tid == me) {
        return -K_EINVAL;
    }

    switch (g_threads[tid].state) {
    case K_UNUSED:
        return -K_EINVAL;
    case K_EXITED:
        return 0;
    default:
        break;
    }

    t = &g_threads[me];
    t->bk = BK_JOIN;
    t->join_tid = tid;
    t->state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void) {
    int i;

    for (i = 0; i < K_MAX_LOCKS; ++i) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    int tid = g_current;
    klock *l;
    kthread *t;

    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (tid == K_TID_NONE) {
        return -K_EINVAL;
    }

    l = &g_locks[lock];
    t = &g_threads[tid];

    if (l->owner == tid) {
        /* Ownership was handed to us while we were blocked. */
        if (t->in_lockq) {
            lockq_remove(l, tid);
            t->in_lockq = 0;
        }
        t->bk = BK_NONE;
        return 0;
    }

    if (l->owner == K_TID_NONE) {
        l->owner = tid;
        return 0;
    }

    if (!t->in_lockq) {
        lockq_push_tail(l, tid);
        t->in_lockq = 1;
    }
    t->bk = BK_LOCK;
    t->b_lock = lock;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    int tid = g_current;
    klock *l;

    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (tid == K_TID_NONE) {
        return -K_EPERM;
    }

    l = &g_locks[lock];
    if (l->owner != tid) {
        return -K_EPERM;
    }
    release_lock(l);
    return 0;
}

int k_lock_destroy(int lock) {
    klock *l;

    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    l = &g_locks[lock];
    if (l->owner != K_TID_NONE || l->qn > 0) {
        return -K_EBUSY;
    }
    l->used = 0;
    l->qn = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_valid(lock)) {
        return K_TID_NONE;
    }
    return g_locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void) {
    int i;

    for (i = 0; i < K_MAX_CONDS; ++i) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    int tid = g_current;
    kcond *c;
    klock *l;
    kthread *t;

    if (!cond_valid(cond) || !lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (tid == K_TID_NONE) {
        return -K_EINVAL;
    }

    c = &g_conds[cond];
    l = &g_locks[lock];
    t = &g_threads[tid];

    if (t->b_cond == cond) {
        /* Retry after being signalled. */
        if (l->owner == tid || l->owner == K_TID_NONE) {
            if (t->in_lockq) {
                lockq_remove(l, tid);
                t->in_lockq = 0;
            }
            l->owner = tid;
            t->b_cond = K_HANDLE_NONE;
            t->b_lock = K_HANDLE_NONE;
            t->bk = BK_NONE;
            return 0;
        }
        if (!t->in_lockq) {
            lockq_push_tail(l, tid);
            t->in_lockq = 1;
        }
        t->bk = BK_LOCK;
        t->state = K_BLOCKED;
        return K_PENDING;
    }

    if (l->owner != tid) {
        return -K_EINVAL; /* caller must own the lock */
    }

    t->b_cond = cond;
    t->b_lock = lock;
    t->bk = BK_COND;
    t->state = K_BLOCKED;
    condq_push_tail(c, tid);

    /* Releasing may hand the lock to the next queued thread. */
    release_lock(l);
    return K_PENDING;
}

int k_cond_signal(int cond) {
    kcond *c;
    int lock;

    if (!cond_valid(cond)) {
        return 0; /* documented: 0; a signal with no waiter does nothing */
    }
    c = &g_conds[cond];
    if (c->qn == 0) {
        return 0;
    }

    lock = g_threads[c->q[0]].b_lock;
    cond_to_lock(c);
    if (lock_valid(lock)) {
        lock_settle(&g_locks[lock]);
    }
    return 0;
}

int k_cond_broadcast(int cond) {
    kcond *c;
    unsigned long touched = 0;
    int i;

    if (!cond_valid(cond)) {
        return 0;
    }
    c = &g_conds[cond];
    if (c->qn == 0) {
        return 0;
    }

    /* Walk the waiter list back to front, pushing each waiter to the front of
     * its lock's queue: the FIFO order of the waiters is preserved. */
    for (i = c->qn - 1; i >= 0; --i) {
        int tid = c->q[i];
        int lock = g_threads[tid].b_lock;

        if (lock_valid(lock)) {
            lockq_push_front(&g_locks[lock], tid);
            g_threads[tid].in_lockq = 1;
            g_threads[tid].bk = BK_LOCK;
            touched |= 1UL << lock;
        }
    }
    c->qn = 0;

    for (i = 0; i < K_MAX_LOCKS; ++i) {
        if (touched & (1UL << i)) {
            lock_settle(&g_locks[i]);
        }
    }
    return 0;
}

int k_cond_destroy(int cond) {
    kcond *c;

    if (!cond_valid(cond)) {
        return -K_EINVAL;
    }
    c = &g_conds[cond];
    if (c->qn > 0) {
        return -K_EBUSY;
    }
    c->used = 0;
    c->qn = 0;
    return 0;
}
