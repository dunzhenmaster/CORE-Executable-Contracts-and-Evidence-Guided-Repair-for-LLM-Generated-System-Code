/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in the fixed tables below; no allocation, no threads,
 * no signals, no atomics.
 */

#include "kernel.h"

/* ------------------------------------------------------------------ types */

typedef struct {
    int state;            /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;
    unsigned long stamp;  /* READY ordering stamp: smaller == READY longer */
    int running;          /* currently inside its step (excluded from pick) */
    int join_target;      /* tid this thread is blocked joining, or NONE */
    int waiting;          /* a k_cond_wait() call is outstanding */
    int wait_cond;        /* cond recorded by that call */
    int wait_lock;        /* lock recorded by that call */
} thread_slot;

typedef struct {
    int used;
    int owner;
    int waiters[K_MAX_THREADS];  /* FIFO of threads blocked acquiring */
    int nwaiters;
} lock_slot;

typedef struct {
    int used;
    int waiters[K_MAX_THREADS];  /* FIFO of threads blocked in k_cond_wait */
    int nwaiters;
} cond_slot;

/* ------------------------------------------------------------------ state */

static thread_slot g_thread[K_MAX_THREADS];
static lock_slot   g_lock[K_MAX_LOCKS];
static cond_slot   g_cond[K_MAX_CONDS];
static unsigned long g_stamp;               /* logical ready clock */
static int g_current = K_TID_NONE;          /* thread being invoked */

/* ---------------------------------------------------------------- helpers */

static int lock_live(int h) {
    return h >= 0 && h < K_MAX_LOCKS && g_lock[h].used;
}

static int cond_live(int h) {
    return h >= 0 && h < K_MAX_CONDS && g_cond[h].used;
}

static int queue_holds(const int *q, int n, int tid) {
    int i;
    for (i = 0; i < n; i++) {
        if (q[i] == tid) return 1;
    }
    return 0;
}

static void queue_push_back(int *q, int *n, int tid) {
    q[*n] = tid;
    (*n)++;
}

static int queue_pop_front(int *q, int *n) {
    int v = q[0];
    int i;
    for (i = 1; i < *n; i++) q[i - 1] = q[i];
    (*n)--;
    return v;
}

/* Move a thread to READY, at the back of the ready queue. */
static void make_ready(int tid) {
    g_thread[tid].state = K_READY;
    g_thread[tid].stamp = ++g_stamp;
}

/* Ready-set selection: oldest stamp wins, lowest tid breaks ties. */
static int pick_ready(void) {
    int best = K_TID_NONE;
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        const thread_slot *t = &g_thread[i];
        if (t->state != K_READY || t->running) continue;
        if (best == K_TID_NONE || t->stamp < g_thread[best].stamp) best = i;
    }
    return best;
}

/*
 * Insert `n` threads at the front of the lock's acquire queue, preserving the
 * order given. If the lock is free, the first of them takes ownership at once
 * and becomes READY (the rest stay queued, still BLOCKED).
 */
static void lock_prepend_waiters(int l, const int *ids, int n) {
    lock_slot *L = &g_lock[l];
    int i;

    if (n <= 0) return;
    if (L->nwaiters + n > K_MAX_THREADS) {
        n = K_MAX_THREADS - L->nwaiters;   /* cannot happen: every thread is in
                                            * at most one place */
        if (n <= 0) return;
    }
    for (i = L->nwaiters - 1; i >= 0; i--) L->waiters[i + n] = L->waiters[i];
    for (i = 0; i < n; i++) L->waiters[i] = ids[i];
    L->nwaiters += n;

    if (L->owner == K_TID_NONE && L->nwaiters > 0) {
        int t = queue_pop_front(L->waiters, &L->nwaiters);
        L->owner = t;
        make_ready(t);
    }
}

/*
 * Drop the caller's ownership; ownership is handed straight to the
 * longest-waiting queued thread, which becomes READY.
 */
static void lock_handoff(int l) {
    lock_slot *L = &g_lock[l];

    L->owner = K_TID_NONE;
    if (L->nwaiters > 0) {
        int t = queue_pop_front(L->waiters, &L->nwaiters);
        L->owner = t;
        make_ready(t);
    }
}

/* Common wake-up path for k_cond_signal (all == 0) and broadcast (all != 0). */
static void cond_wake(int c, int all) {
    cond_slot *C = &g_cond[c];
    int moved[K_MAX_THREADS];
    int nm = 0;
    int i, l;

    if (!C->used || C->nwaiters == 0) return;

    if (all) {
        while (C->nwaiters > 0) moved[nm++] = queue_pop_front(C->waiters, &C->nwaiters);
    } else {
        moved[nm++] = queue_pop_front(C->waiters, &C->nwaiters);
    }

    /* Group by the lock each waiter must re-acquire; keep FIFO order inside
     * each group so broadcast moves waiters to the lock queue in FIFO order. */
    for (l = 0; l < K_MAX_LOCKS; l++) {
        int grp[K_MAX_THREADS];
        int ng = 0;

        for (i = 0; i < nm; i++) {
            if (g_thread[moved[i]].wait_lock == l) grp[ng++] = moved[i];
        }
        if (ng > 0 && lock_live(l)) lock_prepend_waiters(l, grp, ng);
    }
}

static void thread_reset(int tid) {
    thread_slot *t = &g_thread[tid];

    t->fn = NULL;
    t->arg = NULL;
    t->stamp = 0;
    t->running = 0;
    t->join_target = K_TID_NONE;
    t->waiting = 0;
    t->wait_cond = K_HANDLE_NONE;
    t->wait_lock = K_HANDLE_NONE;
}

/* ------------------------------------------------------------------- API  */

void k_init(void) {
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_thread[i].state = K_UNUSED;
        thread_reset(i);
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_lock[i].used = 0;
        g_lock[i].owner = K_TID_NONE;
        g_lock[i].nwaiters = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_cond[i].used = 0;
        g_cond[i].nwaiters = 0;
    }
    g_stamp = 0;
    g_current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int i;

    if (fn == NULL) return K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_thread[i].state == K_UNUSED) {
            thread_reset(i);
            g_thread[i].fn = fn;
            g_thread[i].arg = arg;
            g_thread[i].state = K_READY;
            g_thread[i].stamp = ++g_stamp;
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return g_thread[tid].state;
}

int k_current(void) {
    return g_current;
}

int k_run(int max_steps) {
    int done = 0;

    if (max_steps < 0) return -1;

    while (done < max_steps) {
        int tid = pick_ready();
        int prev;
        thread_slot *t;

        if (tid == K_TID_NONE) break;

        t = &g_thread[tid];
        t->running = 1;
        prev = g_current;
        g_current = tid;

        t->fn(t->arg);

        g_current = prev;
        t->running = 0;

        /* A thread that merely returns stays READY but loses its turn: it goes
         * to the back of the ready queue. */
        if (t->state == K_READY) t->stamp = ++g_stamp;
        done++;
    }
    return done;
}

void k_yield(void) {
    int me = g_current;

    if (me < 0) return;
    if (g_thread[me].state != K_READY) return;
    g_thread[me].stamp = ++g_stamp;
}

void k_exit(void) {
    int me = g_current;
    int i;

    if (me < 0) return;

    g_thread[me].state = K_EXITED;
    g_thread[me].waiting = 0;
    g_thread[me].join_target = K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_thread[i].state == K_BLOCKED && g_thread[i].join_target == me) {
            g_thread[i].join_target = K_TID_NONE;
            make_ready(i);
        }
    }
}

int k_join(int tid) {
    int me = g_current;

    if (me < 0) return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS) return -K_EINVAL;
    if (tid == me) return -K_EINVAL;
    if (g_thread[tid].state == K_UNUSED) return -K_EINVAL;
    if (g_thread[tid].state == K_EXITED) {
        g_thread[me].join_target = K_TID_NONE;
        return 0;
    }

    g_thread[me].join_target = tid;
    g_thread[me].state = K_BLOCKED;
    return K_PENDING;
}

/* ---------------------------------------------------------------- locks   */

int k_lock_create(void) {
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_lock[i].used) {
            g_lock[i].used = 1;
            g_lock[i].owner = K_TID_NONE;
            g_lock[i].nwaiters = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    int me = g_current;
    lock_slot *L;

    if (!lock_live(lock) || me < 0) return -K_EINVAL;
    L = &g_lock[lock];

    if (L->owner == me) return 0;      /* already held by the caller */
    if (L->owner == K_TID_NONE) {
        L->owner = me;
        return 0;
    }

    if (!queue_holds(L->waiters, L->nwaiters, me)) {
        queue_push_back(L->waiters, &L->nwaiters, me);
    }
    g_thread[me].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    int me = g_current;

    if (!lock_live(lock)) return -K_EINVAL;
    if (me < 0 || g_lock[lock].owner != me) return -K_EPERM;

    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    lock_slot *L;

    if (!lock_live(lock)) return -K_EINVAL;
    L = &g_lock[lock];
    if (L->owner != K_TID_NONE || L->nwaiters > 0) return -K_EBUSY;

    L->used = 0;
    L->owner = K_TID_NONE;
    L->nwaiters = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_live(lock)) return K_TID_NONE;
    return g_lock[lock].owner;
}

/* ------------------------------------------------------------ cond vars   */

int k_cond_create(void) {
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_cond[i].used) {
            g_cond[i].used = 1;
            g_cond[i].nwaiters = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    int me = g_current;
    thread_slot *t;
    cond_slot *C;
    lock_slot *L;

    if (me < 0 || !cond_live(cond) || !lock_live(lock)) return -K_EINVAL;
    t = &g_thread[me];
    C = &g_cond[cond];
    L = &g_lock[lock];

    if (t->waiting) {
        /* Retry of an outstanding wait: only the same (cond, lock) pair. */
        if (t->wait_cond != cond || t->wait_lock != lock) return -K_EINVAL;

        if (L->owner == me) {          /* lock re-acquired: wait is over */
            t->waiting = 0;
            t->wait_cond = K_HANDLE_NONE;
            t->wait_lock = K_HANDLE_NONE;
            return 0;
        }
        t->state = K_BLOCKED;          /* still waiting for the lock */
        return K_PENDING;
    }

    if (L->owner != me) return -K_EINVAL;  /* must hold the lock */

    if (!queue_holds(C->waiters, C->nwaiters, me)) {
        queue_push_back(C->waiters, &C->nwaiters, me);
    }
    t->waiting = 1;
    t->wait_cond = cond;
    t->wait_lock = lock;
    t->state = K_BLOCKED;

    /* Atomically release the lock; the next owner is handed the lock now. */
    lock_handoff(lock);
    return K_PENDING;
}

int k_cond_signal(int cond) {
    if (!cond_live(cond)) return 0;
    cond_wake(cond, 0);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (!cond_live(cond)) return 0;
    cond_wake(cond, 1);
    return 0;
}

int k_cond_destroy(int cond) {
    cond_slot *C;

    if (!cond_live(cond)) return -K_EINVAL;
    C = &g_cond[cond];
    if (C->nwaiters > 0) return -K_EBUSY;

    C->used = 0;
    C->nwaiters = 0;
    return 0;
}
