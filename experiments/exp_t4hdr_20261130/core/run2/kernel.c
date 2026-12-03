/*
 * Deterministic cooperative kernel.
 *
 * No threads, no preemption, no allocator: a fixed table of threads plus fixed
 * tables of locks and condition variables, all driven one step at a time by
 * k_run().
 */

#include "kernel.h"

/* What a blocked thread is waiting for (needed to retry its call correctly). */
#define BLOCK_NONE 0
#define BLOCK_LOCK 1
#define BLOCK_COND 2
#define BLOCK_JOIN 3

typedef struct {
    int          state;      /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn  fn;
    void        *arg;
    int          in_ready;   /* already queued in the READY queue */
    int          block_kind;
    int          block_lock;
    int          block_cond;
    int          block_target;
    int          joiners[K_MAX_THREADS]; /* FIFO: threads blocked in k_join(self) */
    int          njoiners;
} k_thread;

typedef struct {
    int used;
    int owner;                        /* tid or K_TID_NONE */
    int waiters[K_MAX_THREADS];       /* FIFO of blocked acquirers */
    int nwait;
} k_lock_obj;

typedef struct {
    int used;
    int waiters[K_MAX_THREADS];       /* FIFO of blocked condition waiters */
    int nwait;
} k_cond_obj;

static k_thread   g_threads[K_MAX_THREADS];
static k_lock_obj g_locks[K_MAX_LOCKS];
static k_cond_obj g_conds[K_MAX_CONDS];

static int g_ready_q[K_MAX_THREADS];
static int g_ready_head;
static int g_ready_count;

static int g_current = K_TID_NONE;

/* ------------------------------------------------------------------ helpers */

static int tid_valid(int tid) {
    return tid >= 0 && tid < K_MAX_THREADS;
}

static int lock_valid(int h) {
    return h >= 0 && h < K_MAX_LOCKS && g_locks[h].used;
}

static int cond_valid(int h) {
    return h >= 0 && h < K_MAX_CONDS && g_conds[h].used;
}

static int in_queue(const int *q, int n, int tid) {
    int i;
    for (i = 0; i < n; i++) {
        if (q[i] == tid) return 1;
    }
    return 0;
}

static void queue_remove(int *q, int *n, int tid) {
    int i, j;
    for (i = 0; i < *n; i++) {
        if (q[i] == tid) {
            for (j = i; j + 1 < *n; j++) q[j] = q[j + 1];
            (*n)--;
            return;
        }
    }
}

static void queue_push_tail(int *q, int *n, int tid) {
    if (*n < K_MAX_THREADS) q[(*n)++] = tid;
}

static void queue_push_front(int *q, int *n, int tid) {
    int i;
    if (*n >= K_MAX_THREADS) return;
    for (i = *n; i > 0; i--) q[i] = q[i - 1];
    q[0] = tid;
    (*n)++;
}

static void ready_push(int tid) {
    if (g_ready_count >= K_MAX_THREADS) return;
    g_ready_q[(g_ready_head + g_ready_count) % K_MAX_THREADS] = tid;
    g_ready_count++;
}

static int ready_pop(void) {
    int tid;
    if (g_ready_count <= 0) return K_TID_NONE;
    tid = g_ready_q[g_ready_head];
    g_ready_head = (g_ready_head + 1) % K_MAX_THREADS;
    g_ready_count--;
    return tid;
}

/* Make a blocked thread READY; it goes to the back of the READY queue. The
 * thread's block_kind is left intact so that the retried call can tell what it
 * was waiting for. */
static void thread_wake(int tid) {
    k_thread *t;
    if (!tid_valid(tid)) return;
    t = &g_threads[tid];
    if (t->state == K_READY && t->in_ready) return;
    t->state = K_READY;
    t->in_ready = 1;
    ready_push(tid);
}

static void lock_give(k_lock_obj *l, int tid) {
    queue_remove(l->waiters, &l->nwait, tid);
    l->owner = tid;
    thread_wake(tid);
}

/* If the lock is free, hand it straight to the longest-waiting thread. */
static void lock_handover(k_lock_obj *l) {
    if (l->owner == K_TID_NONE && l->nwait > 0) {
        lock_give(l, l->waiters[0]);
    }
}

/* ------------------------------------------------------------------- kernel */

void k_init(void) {
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].state = K_UNUSED;
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_threads[i].in_ready = 0;
        g_threads[i].block_kind = BLOCK_NONE;
        g_threads[i].block_lock = K_HANDLE_NONE;
        g_threads[i].block_cond = K_HANDLE_NONE;
        g_threads[i].block_target = K_TID_NONE;
        g_threads[i].njoiners = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].nwait = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].nwait = 0;
    }
    g_ready_head = 0;
    g_ready_count = 0;
    g_current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int i;
    k_thread *t;
    if (fn == NULL) return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_UNUSED || g_threads[i].state == K_EXITED) {
            break;
        }
    }
    if (i == K_MAX_THREADS) return K_TID_NONE;
    t = &g_threads[i];
    t->state = K_READY;
    t->fn = fn;
    t->arg = arg;
    t->in_ready = 1;
    t->block_kind = BLOCK_NONE;
    t->block_lock = K_HANDLE_NONE;
    t->block_cond = K_HANDLE_NONE;
    t->block_target = K_TID_NONE;
    t->njoiners = 0;
    ready_push(i);
    return i;
}

int k_state(int tid) {
    if (!tid_valid(tid)) return K_UNUSED;
    return g_threads[tid].state;
}

int k_current(void) {
    return g_current;
}

int k_run(int max_steps) {
    int steps = 0;
    if (max_steps < 0) return -1;
    while (steps < max_steps) {
        int tid = ready_pop();
        k_thread *t;
        if (tid == K_TID_NONE) break;
        t = &g_threads[tid];
        if (t->state != K_READY || t->fn == NULL) {
            /* Stale queue entry; drop it without counting a step. */
            t->in_ready = 0;
            continue;
        }
        t->in_ready = 0;
        g_current = tid;
        t->fn(t->arg);
        g_current = K_TID_NONE;
        steps++;
        /* A plain return (or k_yield, which already re-queued) leaves the thread
         * READY; blocked/exited threads are not re-queued. */
        if (t->state == K_READY && !t->in_ready) {
            t->in_ready = 1;
            ready_push(tid);
        }
    }
    return steps;
}

void k_yield(void) {
    k_thread *t;
    if (g_current == K_TID_NONE) return;
    t = &g_threads[g_current];
    if (t->state != K_READY) return;
    if (!t->in_ready) {
        t->in_ready = 1;
        ready_push(g_current);
    }
}

void k_exit(void) {
    int tid = g_current;
    k_thread *t;
    int i, n;
    if (tid == K_TID_NONE) return;
    t = &g_threads[tid];
    t->state = K_EXITED;
    t->in_ready = 0;
    t->block_kind = BLOCK_NONE;
    /* Wake everyone joining this thread, in the order they started joining. */
    n = t->njoiners;
    for (i = 0; i < n; i++) {
        int j = t->joiners[i];
        if (!tid_valid(j)) continue;
        if (g_threads[j].state == K_BLOCKED) {
            g_threads[j].block_kind = BLOCK_NONE;
            thread_wake(j);
        }
    }
    t->njoiners = 0;
}

int k_join(int tid) {
    int self = g_current;
    k_thread *me, *tgt;
    if (self == K_TID_NONE) return -K_EINVAL;
    if (!tid_valid(tid) || tid == self) return -K_EINVAL;
    tgt = &g_threads[tid];
    me = &g_threads[self];
    if (tgt->state == K_UNUSED) return -K_EINVAL;
    if (tgt->state == K_EXITED) {
        if (me->block_kind == BLOCK_JOIN && me->block_target == tid) {
            me->block_kind = BLOCK_NONE;
        }
        return 0;
    }
    if (me->block_kind == BLOCK_JOIN && me->block_target == tid) {
        me->state = K_BLOCKED;
        return K_PENDING;
    }
    if (!in_queue(tgt->joiners, tgt->njoiners, self)) {
        queue_push_tail(tgt->joiners, &tgt->njoiners, self);
    }
    me->block_kind = BLOCK_JOIN;
    me->block_target = tid;
    me->state = K_BLOCKED;
    return K_PENDING;
}

/* -------------------------------------------------------------------- locks */

int k_lock_create(void) {
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].nwait = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    k_lock_obj *l;
    k_thread *t;
    int tid = g_current;
    if (!lock_valid(lock)) return -K_EINVAL;
    if (tid == K_TID_NONE) return -K_EINVAL;
    l = &g_locks[lock];
    t = &g_threads[tid];
    if (l->owner == tid) {
        if (t->block_kind == BLOCK_LOCK && t->block_lock == lock) {
            t->block_kind = BLOCK_NONE;
        }
        return 0;
    }
    if (l->owner == K_TID_NONE && l->nwait == 0) {
        l->owner = tid;
        return 0;
    }
    /* No barging: ownership was either handed over or is held. */
    if (!in_queue(l->waiters, l->nwait, tid)) {
        queue_push_tail(l->waiters, &l->nwait, tid);
    }
    t->block_kind = BLOCK_LOCK;
    t->block_lock = lock;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    k_lock_obj *l;
    int tid = g_current;
    if (!lock_valid(lock)) return -K_EINVAL;
    if (tid == K_TID_NONE) return -K_EINVAL;
    l = &g_locks[lock];
    if (l->owner != tid) return -K_EPERM;
    l->owner = K_TID_NONE;
    lock_handover(l);
    return 0;
}

int k_lock_destroy(int lock) {
    k_lock_obj *l;
    if (!lock_valid(lock)) return -K_EINVAL;
    l = &g_locks[lock];
    if (l->owner != K_TID_NONE || l->nwait > 0) return -K_EBUSY;
    l->used = 0;
    l->owner = K_TID_NONE;
    l->nwait = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_valid(lock)) return K_TID_NONE;
    return g_locks[lock].owner;
}

/* -------------------------------------------------------- condition variables */

int k_cond_create(void) {
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].nwait = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    k_cond_obj *c;
    k_lock_obj *l;
    k_thread *t;
    int tid = g_current;
    if (!cond_valid(cond) || !lock_valid(lock)) return -K_EINVAL;
    if (tid == K_TID_NONE) return -K_EINVAL;
    c = &g_conds[cond];
    l = &g_locks[lock];
    t = &g_threads[tid];

    if (t->block_kind == BLOCK_COND && t->block_cond == cond &&
        t->block_lock == lock) {
        /* Retry after being signalled: done once the lock is owned again. */
        if (l->owner == tid) {
            t->block_kind = BLOCK_NONE;
            return 0;
        }
        t->state = K_BLOCKED;
        return K_PENDING;
    }

    if (l->owner != tid) return -K_EINVAL;

    if (!in_queue(c->waiters, c->nwait, tid)) {
        queue_push_tail(c->waiters, &c->nwait, tid);
    }
    t->block_kind = BLOCK_COND;
    t->block_cond = cond;
    t->block_lock = lock;
    /* Release the lock: hand it to the longest-waiting acquirer, if any. */
    l->owner = K_TID_NONE;
    lock_handover(l);
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond) {
    k_cond_obj *c;
    int w, lk;
    if (!cond_valid(cond)) return -K_EINVAL;
    c = &g_conds[cond];
    if (c->nwait == 0) return 0; /* not remembered */
    w = c->waiters[0];
    queue_remove(c->waiters, &c->nwait, w);
    lk = g_threads[w].block_lock;
    if (lock_valid(lk)) {
        k_lock_obj *l = &g_locks[lk];
        if (!in_queue(l->waiters, l->nwait, w)) {
            queue_push_front(l->waiters, &l->nwait, w);
        }
        if (l->owner == K_TID_NONE && l->nwait > 0) {
            lock_give(l, l->waiters[0]);
        }
    }
    return 0;
}

int k_cond_broadcast(int cond) {
    k_cond_obj *c;
    int w[K_MAX_THREADS];
    int affected[K_MAX_LOCKS];
    int n, na, i, k;
    if (!cond_valid(cond)) return -K_EINVAL;
    c = &g_conds[cond];
    n = c->nwait;
    if (n == 0) return 0;
    for (i = 0; i < n; i++) w[i] = c->waiters[i];
    c->nwait = 0;
    na = 0;
    /* Move them to the front of their lock queues in FIFO order: prepending in
     * reverse order leaves the group's relative order intact. */
    for (i = n - 1; i >= 0; i--) {
        int tid = w[i];
        int lk = g_threads[tid].block_lock;
        k_lock_obj *l;
        int seen = 0;
        if (!lock_valid(lk)) continue;
        l = &g_locks[lk];
        if (!in_queue(l->waiters, l->nwait, tid)) {
            queue_push_front(l->waiters, &l->nwait, tid);
        }
        for (k = 0; k < na; k++) {
            if (affected[k] == lk) seen = 1;
        }
        if (!seen && na < K_MAX_LOCKS) affected[na++] = lk;
    }
    for (k = 0; k < na; k++) {
        k_lock_obj *l = &g_locks[affected[k]];
        /* Only the head of the queue takes a free lock; the rest stay blocked. */
        if (l->owner == K_TID_NONE && l->nwait > 0) {
            lock_give(l, l->waiters[0]);
        }
    }
    return 0;
}

int k_cond_destroy(int cond) {
    k_cond_obj *c;
    if (!cond_valid(cond)) return -K_EINVAL;
    c = &g_conds[cond];
    if (c->nwait > 0) return -K_EBUSY;
    c->used = 0;
    c->nwait = 0;
    return 0;
}
