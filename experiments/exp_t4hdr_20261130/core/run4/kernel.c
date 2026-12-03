/*
 * Deterministic cooperative kernel.
 *
 * Everything is bookkeeping in fixed tables (no allocator, no threads, no
 * signals). One scheduling step invokes exactly one READY thread once.
 */

#include "kernel.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Fixed tables                                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    unsigned long seq;   /* READY age: smaller == READY for longer */
} kthread;

typedef struct {
    int used;
    int owner;                       /* tid or K_TID_NONE */
    int waiters[K_MAX_THREADS];      /* FIFO of blocked acquirers */
    int nwaiters;
} klock;

typedef struct {
    int used;
    int waiters[K_MAX_THREADS];      /* FIFO of k_cond_wait() callers */
    int nwaiters;
} kcond;

/* What a BLOCKED thread is waiting for, so that a retried call can tell
 * "first attempt" from "the kernel woke me up". */
enum {
    PEND_NONE = 0,
    PEND_LOCK,
    PEND_COND,
    PEND_JOIN
};

static kthread g_threads[K_MAX_THREADS];
static klock g_locks[K_MAX_LOCKS];
static kcond g_conds[K_MAX_CONDS];

static int g_current;      /* tid being invoked, or K_TID_NONE */
static int g_in_step;      /* non-zero while a thread function runs */
static unsigned long g_seq;/* monotonically increasing READY stamp */

static int g_pend_kind[K_MAX_THREADS];
static int g_pend_obj[K_MAX_THREADS];    /* lock or condition handle */
static int g_pend_lock[K_MAX_THREADS];   /* lock associated with a cond wait */
static int g_pend_target[K_MAX_THREADS]; /* target tid of a join */

/* Per-thread FIFO of joiners waiting for that thread to exit. */
static int g_joiners[K_MAX_THREADS][K_MAX_THREADS];
static int g_njoiners[K_MAX_THREADS];

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static int lock_valid(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && g_locks[h].used;
}

static int cond_valid(int h)
{
    return h >= 0 && h < K_MAX_CONDS && g_conds[h].used;
}

static void thread_make_ready(int tid)
{
    g_threads[tid].state = K_READY;
    g_threads[tid].seq = ++g_seq;
}

static void lock_push_back(int lk, int tid)
{
    klock *l = &g_locks[lk];

    if (l->nwaiters < K_MAX_THREADS)
        l->waiters[l->nwaiters++] = tid;
}

static void lock_push_front(int lk, int tid)
{
    klock *l = &g_locks[lk];
    int i;

    if (l->nwaiters >= K_MAX_THREADS)
        return;
    for (i = l->nwaiters; i > 0; --i)
        l->waiters[i] = l->waiters[i - 1];
    l->waiters[0] = tid;
    l->nwaiters++;
}

static int lock_pop_front(int lk)
{
    klock *l = &g_locks[lk];
    int i;
    int tid;

    if (l->nwaiters <= 0)
        return K_TID_NONE;
    tid = l->waiters[0];
    for (i = 1; i < l->nwaiters; ++i)
        l->waiters[i - 1] = l->waiters[i];
    l->nwaiters--;
    return tid;
}

static int lock_queued(int lk, int tid)
{
    klock *l = &g_locks[lk];
    int i;

    for (i = 0; i < l->nwaiters; ++i)
        if (l->waiters[i] == tid)
            return 1;
    return 0;
}

/*
 * Give the lock up: hand ownership straight to the longest waiting queued
 * thread (it becomes READY and its acquire/cond_wait retry succeeds), or
 * leave the lock free when nobody waits. A merely READY thread can never
 * jump in front of that hand-off because the owner is set here.
 */
static void lock_release_inner(int lk)
{
    klock *l = &g_locks[lk];
    int next = lock_pop_front(lk);

    if (next != K_TID_NONE) {
        l->owner = next;
        thread_make_ready(next);
    } else {
        l->owner = K_TID_NONE;
    }
}

/* Pick the READY thread that has been READY the longest; ties -> lower tid. */
static int pick_ready(void)
{
    int best = K_TID_NONE;
    unsigned long best_seq = 0;
    int i;

    for (i = 0; i < K_MAX_THREADS; ++i) {
        if (g_threads[i].state != K_READY)
            continue;
        if (best == K_TID_NONE || g_threads[i].seq < best_seq) {
            best = i;
            best_seq = g_threads[i].seq;
        }
    }
    return best;
}

static void joiners_push(int target, int tid)
{
    int i;

    for (i = 0; i < g_njoiners[target]; ++i)
        if (g_joiners[target][i] == tid)
            return;
    if (g_njoiners[target] < K_MAX_THREADS)
        g_joiners[target][g_njoiners[target]++] = tid;
}

/* ------------------------------------------------------------------ */
/* Threads / scheduling                                                */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    int i;

    memset(g_threads, 0, sizeof(g_threads));
    memset(g_locks, 0, sizeof(g_locks));
    memset(g_conds, 0, sizeof(g_conds));
    memset(g_pend_kind, 0, sizeof(g_pend_kind));
    memset(g_pend_obj, 0, sizeof(g_pend_obj));
    memset(g_pend_lock, 0, sizeof(g_pend_lock));
    memset(g_pend_target, 0, sizeof(g_pend_target));
    memset(g_joiners, 0, sizeof(g_joiners));
    memset(g_njoiners, 0, sizeof(g_njoiners));

    for (i = 0; i < K_MAX_THREADS; ++i) {
        g_threads[i].fn = 0;
        g_threads[i].arg = 0;
        g_threads[i].state = K_UNUSED;
        g_threads[i].seq = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].nwaiters = 0;
    }
    for (i = 0; i < K_MAX_CONDS; ++i) {
        g_conds[i].used = 0;
        g_conds[i].nwaiters = 0;
    }

    g_current = K_TID_NONE;
    g_in_step = 0;
    g_seq = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == 0)
        return K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; ++i) {
        if (g_threads[i].state != K_UNUSED && g_threads[i].state != K_EXITED)
            continue;

        g_threads[i].fn = fn;
        g_threads[i].arg = arg;
        g_threads[i].state = K_READY;
        g_threads[i].seq = ++g_seq;

        /* fresh slot: forget any stale blocking bookkeeping */
        g_pend_kind[i] = PEND_NONE;
        g_pend_obj[i] = 0;
        g_pend_lock[i] = 0;
        g_pend_target[i] = 0;
        g_njoiners[i] = 0;
        return i;
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return g_threads[tid].state;
}

int k_current(void)
{
    return g_in_step ? g_current : K_TID_NONE;
}

int k_run(int max_steps)
{
    int steps = 0;

    if (max_steps < 0)
        return -1;
    if (g_in_step) /* not re-entrant */
        return 0;

    while (steps < max_steps) {
        int tid = pick_ready();
        k_thread_fn fn;
        void *arg;

        if (tid == K_TID_NONE)
            break;

        fn = g_threads[tid].fn;
        arg = g_threads[tid].arg;

        g_current = tid;
        g_in_step = 1;
        if (fn != 0)
            fn(arg);
        g_in_step = 0;
        g_current = K_TID_NONE;

        /* A thread that merely returned stays READY at the back of the queue.
         * BLOCKED and EXITED threads are simply not touched. */
        if (g_threads[tid].state == K_READY)
            g_threads[tid].seq = ++g_seq;

        steps++;
    }
    return steps;
}

void k_yield(void)
{
    int me;

    if (!g_in_step)
        return;
    me = g_current;
    if (g_threads[me].state != K_READY)
        return; /* has exited or blocked during this step */
    g_threads[me].seq = ++g_seq;
}

void k_exit(void)
{
    int me;
    int i;

    if (!g_in_step)
        return;

    me = g_current;
    g_threads[me].state = K_EXITED;
    g_pend_kind[me] = PEND_NONE;

    /* Wake everyone blocked in k_join(me), in the order they started joining. */
    for (i = 0; i < g_njoiners[me]; ++i) {
        int w = g_joiners[me][i];

        if (g_threads[w].state == K_BLOCKED)
            thread_make_ready(w);
    }
    g_njoiners[me] = 0;
}

int k_join(int tid)
{
    int me;

    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;
    if (g_threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (!g_in_step)
        return -K_EINVAL;

    me = g_current;
    if (tid == me)
        return -K_EINVAL;

    if (g_threads[tid].state == K_EXITED) {
        if (g_pend_kind[me] == PEND_JOIN && g_pend_target[me] == tid)
            g_pend_kind[me] = PEND_NONE;
        return 0;
    }

    /* Retry after having been woken up: the target is gone, unless the slot
     * was recycled by a new spawn. */
    if (g_pend_kind[me] == PEND_JOIN && g_pend_target[me] == tid) {
        joiners_push(tid, me);
        g_threads[me].state = K_BLOCKED;
        return K_PENDING;
    }

    joiners_push(tid, me);
    g_threads[me].state = K_BLOCKED;
    g_pend_kind[me] = PEND_JOIN;
    g_pend_obj[me] = tid;
    g_pend_target[me] = tid;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* Locks                                                              */
/* ------------------------------------------------------------------ */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; ++i) {
        if (g_locks[i].used)
            continue;
        g_locks[i].used = 1;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].nwaiters = 0;
        return i;
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    klock *l;
    int me;

    if (!lock_valid(lock))
        return -K_EINVAL;
    if (!g_in_step)
        return -K_EINVAL;

    l = &g_locks[lock];
    me = g_current;

    if (g_pend_kind[me] == PEND_LOCK && g_pend_obj[me] == lock) {
        if (l->owner == me) {
            g_pend_kind[me] = PEND_NONE;
            return 0;
        }
        /* Still not ours: stay (or go back to) blocked at the back. */
        if (!lock_queued(lock, me))
            lock_push_back(lock, me);
        g_threads[me].state = K_BLOCKED;
        return K_PENDING;
    }

    /* A thread function is re-invoked from its first statement after a
     * blocking call, so a caller may ask again for a lock it already owns:
     * that is an idempotent success (no state change, never queued). */
    if (l->owner == me)
        return 0;

    if (l->owner == K_TID_NONE) {
        l->owner = me;
        return 0;
    }

    if (!lock_queued(lock, me))
        lock_push_back(lock, me);
    g_threads[me].state = K_BLOCKED;
    g_pend_kind[me] = PEND_LOCK;
    g_pend_obj[me] = lock;
    g_pend_lock[me] = lock;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (!g_in_step)
        return -K_EINVAL;

    if (g_locks[lock].owner != g_current)
        return -K_EPERM;

    lock_release_inner(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    klock *l;

    if (!lock_valid(lock))
        return -K_EINVAL;

    l = &g_locks[lock];
    if (l->owner != K_TID_NONE || l->nwaiters > 0)
        return -K_EBUSY;

    l->used = 0;
    l->owner = K_TID_NONE;
    l->nwaiters = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return g_locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* Condition variables                                                */
/* ------------------------------------------------------------------ */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; ++i) {
        if (g_conds[i].used)
            continue;
        g_conds[i].used = 1;
        g_conds[i].nwaiters = 0;
        return i;
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    kcond *c;
    klock *l;
    int me;
    int i;

    if (!g_in_step)
        return -K_EINVAL;

    me = g_current;

    /* Retry of the very same wait: done once the lock is owned again. This is
     * checked before the handle is validated so that a wakeup is never lost
     * even if the condition variable was destroyed in the meantime. */
    if (g_pend_kind[me] == PEND_COND &&
        g_pend_obj[me] == cond &&
        g_pend_lock[me] == lock) {
        if (lock_valid(lock) && g_locks[lock].owner == me) {
            g_pend_kind[me] = PEND_NONE;
            return 0;
        }
        if (!lock_valid(lock))
            return -K_EINVAL;
        /* Not owned yet: remain blocked (kernel will re-invoke later). */
        if (!lock_queued(lock, me))
            lock_push_back(lock, me);
        g_threads[me].state = K_BLOCKED;
        return K_PENDING;
    }

    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;

    c = &g_conds[cond];
    l = &g_locks[lock];

    if (l->owner != me)
        return -K_EINVAL; /* waiter must hold the lock */

    /* Queue at most once. */
    for (i = 0; i < c->nwaiters; ++i)
        if (c->waiters[i] == me)
            return K_PENDING;
    if (c->nwaiters < K_MAX_THREADS)
        c->waiters[c->nwaiters++] = me;

    g_pend_kind[me] = PEND_COND;
    g_pend_obj[me] = cond;
    g_pend_lock[me] = lock;
    g_threads[me].state = K_BLOCKED;

    /* Release the lock, handing it straight to the lock's queue head. */
    lock_release_inner(lock);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    kcond *c;
    int w;
    int lock;
    int i;

    if (!cond_valid(cond))
        return -K_EINVAL;

    c = &g_conds[cond];
    if (c->nwaiters == 0)
        return 0; /* nobody waits: nothing is remembered */

    w = c->waiters[0];
    for (i = 1; i < c->nwaiters; ++i)
        c->waiters[i - 1] = c->waiters[i];
    c->nwaiters--;

    lock = g_pend_lock[w];
    if (!lock_valid(lock)) {
        /* Should not happen; keep the invariant of never losing a wakeup. */
        thread_make_ready(w);
        return 0;
    }

    /* To the head of its lock's queue: it cannot be overtaken. */
    lock_push_front(lock, w);

    if (g_locks[lock].owner == K_TID_NONE) {
        int next = lock_pop_front(lock);

        g_locks[lock].owner = next;
        thread_make_ready(next); /* stays PEND_COND: cond_wait retry -> 0 */
    }
    return 0;
}

int k_cond_broadcast(int cond)
{
    kcond *c;
    int tmp[K_MAX_THREADS];
    int n;
    int i;

    if (!cond_valid(cond))
        return -K_EINVAL;

    c = &g_conds[cond];
    n = c->nwaiters;
    if (n == 0)
        return 0;

    for (i = 0; i < n; ++i)
        tmp[i] = c->waiters[i];
    c->nwaiters = 0;

    /* Push onto the lock queues front; walking backwards keeps the relative
     * FIFO order of the waiters inside each lock's queue. */
    for (i = n - 1; i >= 0; --i) {
        int lock = g_pend_lock[tmp[i]];

        if (!lock_valid(lock)) {
            thread_make_ready(tmp[i]);
            continue;
        }
        lock_push_front(lock, tmp[i]);
    }

    /* A free lock goes to its head only; everyone else keeps waiting. */
    for (i = 0; i < n; ++i) {
        int lock = g_pend_lock[tmp[i]];

        if (!lock_valid(lock))
            continue;
        if (g_locks[lock].owner != K_TID_NONE)
            continue;
        if (g_locks[lock].nwaiters <= 0)
            continue;

        {
            int next = lock_pop_front(lock);

            g_locks[lock].owner = next;
            thread_make_ready(next);
        }
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    kcond *c;

    if (!cond_valid(cond))
        return -K_EINVAL;

    c = &g_conds[cond];
    if (c->nwaiters > 0)
        return -K_EBUSY;

    c->used = 0;
    c->nwaiters = 0;
    return 0;
}
