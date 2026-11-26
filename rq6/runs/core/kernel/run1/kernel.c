#include "kernel.h"

#include <stddef.h>

/* Per-thread wait kinds. */
#define WAIT_NONE 0
#define WAIT_LOCK 1
#define WAIT_COND 2
#define WAIT_JOIN 3

typedef struct {
    int state;                 /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;
    unsigned long ready_seq;   /* readiness age; smaller == READY longer */
    int wait_kind;
    int wait_lock;             /* lock being acquired, or lock for cond_wait */
    int wait_cond;             /* condition variable being waited on */
    int join_q[K_MAX_THREADS]; /* threads joining on this thread, FIFO */
    int join_qlen;
    int join_done;             /* target whose exit already satisfied my join */
} thread_t;

typedef struct {
    int used;
    int owner;                 /* tid or K_TID_NONE */
    int q[K_MAX_THREADS];      /* FIFO of waiting tids */
    int qlen;
} lock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];      /* FIFO of waiting tids */
    int qlen;
} cond_t;

static thread_t g_threads[K_MAX_THREADS];
static lock_t g_locks[K_MAX_LOCKS];
static cond_t g_conds[K_MAX_CONDS];
static int g_current = K_TID_NONE;
static int g_in_step = 0;
static unsigned long g_seq = 0;

/* ------------------------------------------------------------------ */
/* Fixed-size FIFO helpers                                             */
/* ------------------------------------------------------------------ */

static int q_find(const int *q, int n, int tid) {
    int i;
    for (i = 0; i < n; ++i) {
        if (q[i] == tid) {
            return i;
        }
    }
    return -1;
}

static int q_pop_front(int *q, int *n) {
    int tid;
    int i;
    if (*n <= 0) {
        return K_TID_NONE;
    }
    tid = q[0];
    for (i = 1; i < *n; ++i) {
        q[i - 1] = q[i];
    }
    --(*n);
    return tid;
}

static void q_push_back(int *q, int *n, int tid) {
    if (q_find(q, *n, tid) >= 0) {
        return;
    }
    if (*n < K_MAX_THREADS) {
        q[(*n)++] = tid;
    }
}

static void q_push_front(int *q, int *n, int tid) {
    int i;
    if (q_find(q, *n, tid) >= 0) {
        return;
    }
    if (*n >= K_MAX_THREADS) {
        return;
    }
    for (i = *n; i > 0; --i) {
        q[i] = q[i - 1];
    }
    q[0] = tid;
    ++(*n);
}

static void q_remove(int *q, int *n, int tid) {
    int i = q_find(q, *n, tid);
    int j;
    if (i < 0) {
        return;
    }
    for (j = i; j + 1 < *n; ++j) {
        q[j] = q[j + 1];
    }
    --(*n);
}

/* ------------------------------------------------------------------ */
/* Internal helpers                                                    */
/* ------------------------------------------------------------------ */

static int lock_valid(int h) {
    return h >= 0 && h < K_MAX_LOCKS && g_locks[h].used;
}

static int cond_valid(int h) {
    return h >= 0 && h < K_MAX_CONDS && g_conds[h].used;
}

/* Move a blocked thread to READY.  A thread that is already READY keeps its
 * place in the (logical) ready queue. */
static void make_ready(int tid) {
    thread_t *t;
    if (tid < 0 || tid >= K_MAX_THREADS) {
        return;
    }
    t = &g_threads[tid];
    if (t->state == K_BLOCKED) {
        t->state = K_READY;
        t->ready_seq = ++g_seq;
    }
}

/* Release ownership of a lock: hand it directly to the FIFO head, if any. */
static void lock_handoff(int lock) {
    lock_t *l = &g_locks[lock];
    int next;
    if (l->qlen > 0) {
        next = q_pop_front(l->q, &l->qlen);
        l->owner = next;
        make_ready(next);
    } else {
        l->owner = K_TID_NONE;
    }
}

/* Pick the READY thread that has been READY longest; lower tid wins ties. */
static int pick_ready(void) {
    int best = K_TID_NONE;
    unsigned long best_seq = 0;
    int i;
    for (i = 0; i < K_MAX_THREADS; ++i) {
        const thread_t *t = &g_threads[i];
        if (t->state != K_READY) {
            continue;
        }
        if (best == K_TID_NONE || t->ready_seq < best_seq ||
            (t->ready_seq == best_seq && i < best)) {
            best = i;
            best_seq = t->ready_seq;
        }
    }
    return best;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

void k_init(void) {
    int i;
    for (i = 0; i < K_MAX_THREADS; ++i) {
        thread_t *t = &g_threads[i];
        t->state = K_UNUSED;
        t->fn = NULL;
        t->arg = NULL;
        t->ready_seq = 0;
        t->wait_kind = WAIT_NONE;
        t->wait_lock = K_HANDLE_NONE;
        t->wait_cond = K_HANDLE_NONE;
        t->join_qlen = 0;
        t->join_done = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].qlen = 0;
    }
    for (i = 0; i < K_MAX_CONDS; ++i) {
        g_conds[i].used = 0;
        g_conds[i].qlen = 0;
    }
    g_current = K_TID_NONE;
    g_in_step = 0;
    g_seq = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int i;
    if (fn == NULL) {
        return K_TID_NONE;
    }
    for (i = 0; i < K_MAX_THREADS; ++i) {
        thread_t *t = &g_threads[i];
        if (t->state == K_UNUSED || t->state == K_EXITED) {
            t->state = K_READY;
            t->fn = fn;
            t->arg = arg;
            t->ready_seq = ++g_seq;
            t->wait_kind = WAIT_NONE;
            t->wait_lock = K_HANDLE_NONE;
            t->wait_cond = K_HANDLE_NONE;
            t->join_qlen = 0;
            t->join_done = K_TID_NONE;
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) {
        return K_UNUSED;
    }
    return g_threads[tid].state;
}

int k_current(void) {
    return g_in_step ? g_current : K_TID_NONE;
}

int k_run(int max_steps) {
    int steps = 0;
    int saved_current = g_current;
    int saved_in_step = g_in_step;

    if (max_steps < 0) {
        return -1;
    }

    while (steps < max_steps) {
        int tid = pick_ready();
        k_thread_fn fn;
        void *arg;

        if (tid == K_TID_NONE) {
            break;
        }
        fn = g_threads[tid].fn;
        arg = g_threads[tid].arg;

        g_current = tid;
        g_in_step = 1;
        fn(arg);
        g_in_step = 0;
        g_current = K_TID_NONE;

        /* A thread that simply returned (or yielded) stays READY and goes to
         * the back of the ready queue. */
        if (g_threads[tid].state == K_READY) {
            g_threads[tid].ready_seq = ++g_seq;
        }
        ++steps;
    }

    g_current = saved_current;
    g_in_step = saved_in_step;
    return steps;
}

void k_yield(void) {
    thread_t *t;
    if (!g_in_step || g_current == K_TID_NONE) {
        return;
    }
    t = &g_threads[g_current];
    if (t->state == K_READY) {
        t->ready_seq = ++g_seq;
    }
}

void k_exit(void) {
    thread_t *t;
    int i;

    if (!g_in_step || g_current == K_TID_NONE) {
        return;
    }
    t = &g_threads[g_current];
    if (t->state == K_EXITED) {
        return;
    }

    /* Drop any lingering queue membership. */
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        if (g_locks[i].used) {
            q_remove(g_locks[i].q, &g_locks[i].qlen, g_current);
        }
    }
    for (i = 0; i < K_MAX_CONDS; ++i) {
        if (g_conds[i].used) {
            q_remove(g_conds[i].q, &g_conds[i].qlen, g_current);
        }
    }

    t->state = K_EXITED;
    t->wait_kind = WAIT_NONE;

    /* Wake every thread joining on this tid, in join order. */
    for (i = 0; i < t->join_qlen; ++i) {
        int j = t->join_q[i];
        g_threads[j].join_done = g_current;
        make_ready(j);
    }
    t->join_qlen = 0;
}

int k_join(int tid) {
    thread_t *target;
    thread_t *me;
    int self;

    if (tid < 0 || tid >= K_MAX_THREADS) {
        return -K_EINVAL;
    }
    if (!g_in_step || g_current == K_TID_NONE) {
        /* No caller exists to block; joining a thread that has already
         * exited still completes immediately. */
        if (g_threads[tid].state == K_EXITED) {
            return 0;
        }
        return -K_EINVAL;
    }
    self = g_current;
    if (tid == self) {
        return -K_EINVAL;
    }
    target = &g_threads[tid];
    me = &g_threads[self];
    if (me->join_done == tid) {
        me->join_done = K_TID_NONE;
        if (me->wait_kind == WAIT_JOIN) {
            me->wait_kind = WAIT_NONE;
        }
        return 0;
    }
    if (target->state == K_UNUSED) {
        return -K_EINVAL;
    }
    if (target->state == K_EXITED) {
        if (me->wait_kind == WAIT_JOIN) {
            me->wait_kind = WAIT_NONE;
        }
        return 0;
    }

    q_push_back(target->join_q, &target->join_qlen, self);
    me->wait_kind = WAIT_JOIN;
    me->state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* Locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void) {
    int i;
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    lock_t *l;
    thread_t *me;
    int t;

    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (!g_in_step || g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    t = g_current;
    me = &g_threads[t];
    l = &g_locks[lock];

    /* Already owned by the caller (either genuinely, or handed over to this
     * queued waiter by a release). */
    if (l->owner == t) {
        q_remove(l->q, &l->qlen, t);
        if (me->wait_kind == WAIT_LOCK) {
            me->wait_kind = WAIT_NONE;
            me->wait_lock = K_HANDLE_NONE;
        }
        return 0;
    }

    /* Free and nobody queued: acquire immediately.  A lock with queued
     * waiters is never taken by a merely-READY thread. */
    if (l->owner == K_TID_NONE && l->qlen == 0) {
        l->owner = t;
        return 0;
    }

    q_push_back(l->q, &l->qlen, t);
    me->wait_kind = WAIT_LOCK;
    me->wait_lock = lock;
    me->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    lock_t *l;
    int t;

    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (!g_in_step || g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    t = g_current;
    l = &g_locks[lock];
    if (l->owner != t) {
        return -K_EPERM;
    }
    q_remove(l->q, &l->qlen, t);
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    lock_t *l;
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    l = &g_locks[lock];
    if (l->owner != K_TID_NONE || l->qlen != 0) {
        return -K_EBUSY;
    }
    l->used = 0;
    l->qlen = 0;
    l->owner = K_TID_NONE;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_valid(lock)) {
        return K_TID_NONE;
    }
    return g_locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* Condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void) {
    int i;
    for (i = 0; i < K_MAX_CONDS; ++i) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    cond_t *c;
    lock_t *l;
    thread_t *me;
    int t;

    if (!cond_valid(cond) || !lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (!g_in_step || g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    t = g_current;
    me = &g_threads[t];
    c = &g_conds[cond];
    l = &g_locks[lock];

    /* Retry of a previously blocked wait. */
    if (me->wait_kind == WAIT_COND && me->wait_cond == cond &&
        me->wait_lock == lock) {
        if (l->owner == t) {
            q_remove(l->q, &l->qlen, t);
            q_remove(c->q, &c->qlen, t);
            me->wait_kind = WAIT_NONE;
            me->wait_cond = K_HANDLE_NONE;
            me->wait_lock = K_HANDLE_NONE;
            return 0;
        }
        me->state = K_BLOCKED;
        return K_PENDING;
    }

    /* First wait: the caller must own the lock. */
    if (l->owner != t) {
        return -K_EINVAL;
    }

    q_push_back(c->q, &c->qlen, t);
    me->wait_kind = WAIT_COND;
    me->wait_cond = cond;
    me->wait_lock = lock;
    me->state = K_BLOCKED;
    /* Release the associated lock, handing it to its queue head if any. */
    lock_handoff(lock);
    return K_PENDING;
}

int k_cond_signal(int cond) {
    cond_t *c;
    lock_t *l;
    thread_t *wt;
    int w;
    int lh;

    if (!cond_valid(cond)) {
        return -K_EINVAL;
    }
    c = &g_conds[cond];
    if (c->qlen == 0) {
        /* No waiter: do nothing (and remember nothing). */
        return 0;
    }

    w = q_pop_front(c->q, &c->qlen);
    wt = &g_threads[w];
    lh = wt->wait_lock;
    if (!lock_valid(lh)) {
        make_ready(w);
        return 0;
    }
    l = &g_locks[lh];

    /* Move the longest-waiting waiter to the front of the lock's queue.
     * The waiter stays BLOCKED there while the lock is owned by someone else:
     * it may only run once it actually owns the lock (immediately if the lock
     * is free, otherwise when the owner hands the lock over). */
    q_push_front(l->q, &l->qlen, w);
    if (l->owner == K_TID_NONE) {
        /* Lock is free: the waiter takes ownership immediately. */
        q_remove(l->q, &l->qlen, w);
        l->owner = w;
        make_ready(w);
    }
    return 0;
}

int k_cond_broadcast(int cond) {
    cond_t *c;
    int snapshot[K_MAX_THREADS];
    int n;
    int i;

    if (!cond_valid(cond)) {
        return -K_EINVAL;
    }
    c = &g_conds[cond];
    n = c->qlen;
    if (n == 0) {
        return 0;
    }
    for (i = 0; i < n; ++i) {
        snapshot[i] = c->q[i];
    }
    c->qlen = 0;

    /* Pass 1: in FIFO order, any waiter whose lock is free takes it. */
    for (i = 0; i < n; ++i) {
        int w = snapshot[i];
        int lh = g_threads[w].wait_lock;
        lock_t *l;
        if (!lock_valid(lh)) {
            continue;
        }
        l = &g_locks[lh];
        if (l->owner == K_TID_NONE) {
            q_remove(l->q, &l->qlen, w);
            l->owner = w;
        }
    }

    /* Pass 2: only waiters that actually own their lock become READY, in FIFO
     * order; the others remain BLOCKED in the lock's queue until the owner
     * hands the lock over. */
    for (i = 0; i < n; ++i) {
        int w = snapshot[i];
        int lh = g_threads[w].wait_lock;
        if (!lock_valid(lh)) {
            make_ready(w);
            continue;
        }
        if (g_locks[lh].owner == w) {
            make_ready(w);
        }
    }

    /* Pass 3: waiters that did not get ownership are moved to the front of
     * their lock's queue, preserving their FIFO order. */
    for (i = n - 1; i >= 0; --i) {
        int w = snapshot[i];
        int lh = g_threads[w].wait_lock;
        lock_t *l;
        if (!lock_valid(lh)) {
            continue;
        }
        l = &g_locks[lh];
        if (l->owner == w) {
            continue;
        }
        q_push_front(l->q, &l->qlen, w);
    }
    return 0;
}

int k_cond_destroy(int cond) {
    cond_t *c;
    if (!cond_valid(cond)) {
        return -K_EINVAL;
    }
    c = &g_conds[cond];
    if (c->qlen != 0) {
        return -K_EBUSY;
    }
    c->used = 0;
    return 0;
}
