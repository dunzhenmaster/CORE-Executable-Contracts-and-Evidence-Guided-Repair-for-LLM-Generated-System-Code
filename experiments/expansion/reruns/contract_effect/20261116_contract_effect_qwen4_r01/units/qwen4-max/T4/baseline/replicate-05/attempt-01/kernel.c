#include "kernel.h"

#define QCAP K_MAX_THREADS

typedef struct {
    int v[QCAP];
    int n;
} queue;

static void q_push(queue *q, int x) {
    if (q->n < QCAP) q->v[q->n++] = x;
}

static void q_insert(queue *q, int pos, int x) {
    if (q->n >= QCAP) return;
    for (int i = q->n; i > pos; i--) q->v[i] = q->v[i - 1];
    q->v[pos] = x;
    q->n++;
}

static int q_pop(queue *q) {
    if (q->n == 0) return -1;
    int x = q->v[0];
    for (int i = 1; i < q->n; i++) q->v[i - 1] = q->v[i];
    q->n--;
    return x;
}

static int q_contains(const queue *q, int x) {
    for (int i = 0; i < q->n; i++)
        if (q->v[i] == x) return 1;
    return 0;
}

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
    int join_tid;      /* target of a pending join, or -1 */
    int pending_cond;  /* cond being waited on, or -1 */
    int pending_lock;  /* lock tied to that cond wait, or -1 */
} thread_t;

typedef struct {
    int used;
    int owner;
    queue waiters;
} lock_t;

typedef struct {
    int used;
    queue waiters;
} cond_t;

static thread_t threads[K_MAX_THREADS];
static lock_t locks[K_MAX_LOCKS];
static cond_t conds[K_MAX_CONDS];
static queue ready;
static int current;

static int valid_tid(int tid) {
    return tid >= 0 && tid < K_MAX_THREADS && threads[tid].state != K_UNUSED;
}

static int valid_lock(int l) {
    return l >= 0 && l < K_MAX_LOCKS && locks[l].used;
}

static int valid_cond(int c) {
    return c >= 0 && c < K_MAX_CONDS && conds[c].used;
}

static void make_ready(int tid) {
    threads[tid].state = K_READY;
    q_push(&ready, tid);
}

/* Hand the lock to the longest-waiting queued thread, if any. */
static void lock_handoff(int l) {
    lock_t *lk = &locks[l];
    if (lk->waiters.n > 0) {
        int w = q_pop(&lk->waiters);
        lk->owner = w;
        make_ready(w);
    } else {
        lk->owner = K_TID_NONE;
    }
}

void k_init(void) {
    for (int i = 0; i < K_MAX_THREADS; i++) {
        threads[i].state = K_UNUSED;
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].join_tid = -1;
        threads[i].pending_cond = -1;
        threads[i].pending_lock = -1;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].used = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].waiters.n = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        conds[i].used = 0;
        conds[i].waiters.n = 0;
    }
    ready.n = 0;
    current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg) {
    if (fn == NULL) return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].join_tid = -1;
            threads[i].pending_cond = -1;
            threads[i].pending_lock = -1;
            make_ready(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return threads[tid].state;
}

int k_current(void) { return current; }

int k_run(int max_steps) {
    if (max_steps < 0) return -1;
    int steps = 0;
    while (steps < max_steps && ready.n > 0) {
        int tid = q_pop(&ready);
        current = tid;
        threads[tid].fn(threads[tid].arg);
        current = K_TID_NONE;
        if (threads[tid].state == K_READY) q_push(&ready, tid);
        steps++;
    }
    return steps;
}

void k_yield(void) {
    /* Returning from the step already requeues the caller at the back. */
}

void k_exit(void) {
    if (current == K_TID_NONE) return;
    int me = current;
    threads[me].state = K_EXITED;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_BLOCKED && threads[i].join_tid == me) {
            threads[i].join_tid = -1;
            make_ready(i);
        }
    }
}

int k_join(int tid) {
    if (current == K_TID_NONE) return -K_EINVAL;
    if (!valid_tid(tid) || tid == current) return -K_EINVAL;
    if (threads[tid].state == K_EXITED) {
        threads[current].join_tid = -1;
        return 0;
    }
    threads[current].join_tid = tid;
    threads[current].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void) {
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].used) {
            locks[i].used = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].waiters.n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    if (current == K_TID_NONE || !valid_lock(lock)) return -K_EINVAL;
    lock_t *lk = &locks[lock];
    if (lk->owner == K_TID_NONE) {
        lk->owner = current;
        return 0;
    }
    if (lk->owner == current) return 0; /* retry after handoff */
    if (!q_contains(&lk->waiters, current)) q_push(&lk->waiters, current);
    threads[current].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (!valid_lock(lock)) return -K_EINVAL;
    if (current == K_TID_NONE || locks[lock].owner != current) return -K_EPERM;
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (!valid_lock(lock)) return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].waiters.n > 0)
        return -K_EBUSY;
    locks[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!valid_lock(lock)) return K_TID_NONE;
    return locks[lock].owner;
}

int k_cond_create(void) {
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].used) {
            conds[i].used = 1;
            conds[i].waiters.n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    if (current == K_TID_NONE || !valid_cond(cond) || !valid_lock(lock))
        return -K_EINVAL;
    thread_t *me = &threads[current];
    lock_t *lk = &locks[lock];

    if (me->pending_cond == cond && me->pending_lock == lock) {
        /* Retry of a signalled wait: complete once we own the lock again. */
        if (lk->owner == current) {
            me->pending_cond = -1;
            me->pending_lock = -1;
            return 0;
        }
        /* Signalled but the lock has not been released yet; we are already
         * queued on the lock, so block until handoff. */
        me->state = K_BLOCKED;
        return K_PENDING;
    }

    if (lk->owner != current) return -K_EINVAL;
    lock_handoff(lock);
    q_push(&conds[cond].waiters, current);
    me->pending_cond = cond;
    me->pending_lock = lock;
    me->state = K_BLOCKED;
    return K_PENDING;
}

/* Move up to `count` longest-waiting cond waiters to the front of their lock
 * queues, preserving FIFO order, and make them READY. */
static void cond_move(int cond, int count) {
    cond_t *cv = &conds[cond];
    int ws[QCAP];
    int n = 0;
    while (n < count && cv->waiters.n > 0) ws[n++] = q_pop(&cv->waiters);
    if (n == 0) return;

    int inserted[K_MAX_LOCKS] = {0};
    for (int i = 0; i < n; i++) {
        int l = threads[ws[i]].pending_lock;
        q_insert(&locks[l].waiters, inserted[l]++, ws[i]);
    }
    for (int i = 0; i < n; i++) make_ready(ws[i]);
    for (int l = 0; l < K_MAX_LOCKS; l++) {
        if (inserted[l] > 0 && locks[l].owner == K_TID_NONE)
            locks[l].owner = q_pop(&locks[l].waiters);
    }
}

int k_cond_signal(int cond) {
    if (valid_cond(cond)) cond_move(cond, 1);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (valid_cond(cond)) cond_move(cond, QCAP);
    return 0;
}

int k_cond_destroy(int cond) {
    if (!valid_cond(cond)) return -K_EINVAL;
    if (conds[cond].waiters.n > 0) return -K_EBUSY;
    conds[cond].used = 0;
    return 0;
}