#include <string.h>

#include "kernel.h"

/* Blocking reason recorded per thread. */
enum {
    BLK_NONE = 0,
    BLK_LOCK = 1,
    BLK_COND = 2,
    BLK_JOIN = 3
};

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;                 /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    int block_type;            /* BLK_* */
    int block_lock;            /* lock handle for BLK_LOCK / BLK_COND */
    int block_cond;            /* cond handle for BLK_COND */
    int join_tid;              /* target tid for BLK_JOIN */
} kthread_t;

typedef struct {
    int used;
    int owner;                 /* tid, or K_TID_NONE */
    int q[K_MAX_THREADS];      /* FIFO queue of waiting tids */
    int n;
} klock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];      /* FIFO queue of waiting tids */
    int n;
} kcond_t;

static kthread_t T[K_MAX_THREADS];
static klock_t   L[K_MAX_LOCKS];
static kcond_t   C[K_MAX_CONDS];

static int cur;               /* tid currently being invoked */
static int rq[K_MAX_THREADS]; /* READY FIFO queue */
static int nrq;

/* ------------------------------------------------------------------ */
/* Small fixed-size queue helpers (no allocation).                    */
/* ------------------------------------------------------------------ */

static int q_contains(const int *q, int n, int t) {
    for (int i = 0; i < n; i++) {
        if (q[i] == t) return 1;
    }
    return 0;
}

static void q_push_back(int *q, int *n, int t) {
    if (!q_contains(q, *n, t)) q[(*n)++] = t;
}

static void q_push_front(int *q, int *n, int t) {
    for (int i = 0; i < *n; i++) {
        if (q[i] == t) {
            for (int j = i; j + 1 < *n; j++) q[j] = q[j + 1];
            (*n)--;
            break;
        }
    }
    for (int i = *n; i > 0; i--) q[i] = q[i - 1];
    q[0] = t;
    (*n)++;
}

static int q_pop_front(int *q, int *n) {
    int t = q[0];
    for (int i = 0; i + 1 < *n; i++) q[i] = q[i + 1];
    (*n)--;
    return t;
}

/* READY queue: enqueue at back, first dropping any stale entry so a
 * tid can never appear twice. */
static void rq_remove(int t) {
    for (int i = 0; i < nrq; i++) {
        if (rq[i] == t) {
            for (int j = i; j + 1 < nrq; j++) rq[j] = rq[j + 1];
            nrq--;
            return;
        }
    }
}

static void rq_push(int t) {
    rq_remove(t);
    rq[nrq++] = t;
}

static int rq_pop(void) {
    int t = rq[0];
    for (int i = 0; i + 1 < nrq; i++) rq[i] = rq[i + 1];
    nrq--;
    return t;
}

/* ------------------------------------------------------------------ */
/* Validation.                                                        */
/* ------------------------------------------------------------------ */

static int valid_lock(int h) {
    return h >= 0 && h < K_MAX_LOCKS && L[h].used;
}

static int valid_cond(int h) {
    return h >= 0 && h < K_MAX_CONDS && C[h].used;
}

/* ------------------------------------------------------------------ */
/* Lock handoff: ownership goes directly to the longest waiter.       */
/* ------------------------------------------------------------------ */

static void lock_grant(int h) {
    klock_t *l = &L[h];
    if (l->n > 0) {
        int t = q_pop_front(l->q, &l->n);
        l->owner = t;
        /* A pure lock waiter finishes its blocking call; a condition
         * waiter keeps BLK_COND so its k_cond_wait() retry completes. */
        if (T[t].block_type == BLK_LOCK) T[t].block_type = BLK_NONE;
        T[t].state = K_READY;
        rq_push(t);
    } else {
        l->owner = K_TID_NONE;
    }
}

/* ------------------------------------------------------------------ */
/* Kernel / thread lifecycle.                                         */
/* ------------------------------------------------------------------ */

void k_init(void) {
    memset(T, 0, sizeof(T));
    memset(L, 0, sizeof(L));
    memset(C, 0, sizeof(C));
    memset(rq, 0, sizeof(rq));
    nrq = 0;
    cur = K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        T[i].state = K_UNUSED;
        T[i].block_type = BLK_NONE;
        T[i].block_lock = K_HANDLE_NONE;
        T[i].block_cond = K_HANDLE_NONE;
        T[i].join_tid = K_TID_NONE;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) L[i].owner = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg) {
    if (fn == NULL) return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        /* K_UNUSED slots and slots left behind by exited threads are
         * both reusable (see kernel.h k_spawn contract). */
        if (T[i].state == K_UNUSED || T[i].state == K_EXITED) {
            T[i].fn = fn;
            T[i].arg = arg;
            T[i].state = K_READY;
            T[i].block_type = BLK_NONE;
            T[i].block_lock = K_HANDLE_NONE;
            T[i].block_cond = K_HANDLE_NONE;
            T[i].join_tid = K_TID_NONE;
            rq_push(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return T[tid].state;
}

int k_current(void) {
    return cur;
}

int k_run(int max_steps) {
    if (max_steps < 0) return -1;
    int done = 0;
    while (done < max_steps && nrq > 0) {
        int t = rq_pop();
        cur = t;
        T[t].fn(T[t].arg);
        cur = K_TID_NONE;
        /* Returning normally or k_yield() sends the READY thread to the
         * back. BLOCKED / EXITED threads stay out of the queue. */
        if (T[t].state == K_READY) rq_push(t);
        done++;
    }
    return done;
}

void k_yield(void) {
    /* A normal return already places the caller at the back of the
     * READY queue, so there is nothing extra to do. */
}

void k_exit(void) {
    int t = cur;
    if (t == K_TID_NONE) return;
    T[t].state = K_EXITED;
    T[t].block_type = BLK_NONE;
    /* Wake every thread blocked joining this one. */
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (T[i].state == K_BLOCKED &&
            T[i].block_type == BLK_JOIN &&
            T[i].join_tid == t) {
            T[i].block_type = BLK_NONE;
            T[i].join_tid = K_TID_NONE;
            T[i].state = K_READY;
            rq_push(i);
        }
    }
}

int k_join(int tid) {
    if (cur == K_TID_NONE) return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS || T[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (tid == cur) return -K_EINVAL;
    if (T[tid].state == K_EXITED) return 0;

    kthread_t *me = &T[cur];
    me->state = K_BLOCKED;
    me->block_type = BLK_JOIN;
    me->join_tid = tid;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* Locks.                                                             */
/* ------------------------------------------------------------------ */

int k_lock_create(void) {
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!L[i].used) {
            memset(&L[i], 0, sizeof(L[i]));
            L[i].used = 1;
            L[i].owner = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    if (cur == K_TID_NONE || !valid_lock(lock)) return -K_EINVAL;
    klock_t *l = &L[lock];
    kthread_t *me = &T[cur];

    if (l->owner == cur) return 0;
    if (l->owner == K_TID_NONE) {
        l->owner = cur;
        return 0;
    }
    /* Held by another thread: queue (once) and block. */
    if (me->block_type != BLK_LOCK) q_push_back(l->q, &l->n, cur);
    me->block_type = BLK_LOCK;
    me->block_lock = lock;
    me->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (cur == K_TID_NONE || !valid_lock(lock)) return -K_EINVAL;
    klock_t *l = &L[lock];
    if (l->owner != cur) return -K_EPERM;
    lock_grant(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (!valid_lock(lock)) return -K_EINVAL;
    klock_t *l = &L[lock];
    if (l->owner != K_TID_NONE || l->n > 0) return -K_EBUSY;
    l->used = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!valid_lock(lock)) return K_TID_NONE;
    return L[lock].owner;
}

/* ------------------------------------------------------------------ */
/* Condition variables.                                               */
/* ------------------------------------------------------------------ */

int k_cond_create(void) {
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!C[i].used) {
            memset(&C[i], 0, sizeof(C[i]));
            C[i].used = 1;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    if (cur == K_TID_NONE || !valid_cond(cond) || !valid_lock(lock))
        return -K_EINVAL;
    kthread_t *me = &T[cur];

    /* Retry after a signal: complete once the lock is owned again. */
    if (me->block_type == BLK_COND &&
        me->block_cond == cond && me->block_lock == lock) {
        if (L[lock].owner == cur) {
            me->block_type = BLK_NONE;
            me->block_cond = K_HANDLE_NONE;
            me->block_lock = K_HANDLE_NONE;
            return 0;
        }
        return K_PENDING;
    }

    /* Fresh wait: the caller must own the lock. */
    if (L[lock].owner != cur) return -K_EINVAL;

    /* Release the lock (with direct handoff to any lock waiter), then
     * block on the condition. */
    lock_grant(lock);
    q_push_back(C[cond].q, &C[cond].n, cur);
    me->state = K_BLOCKED;
    me->block_type = BLK_COND;
    me->block_cond = cond;
    me->block_lock = lock;
    return K_PENDING;
}

int k_cond_signal(int cond) {
    /* Contract: always returns 0; an unknown/empty condition is a no-op. */
    if (!valid_cond(cond)) return 0;
    kcond_t *c = &C[cond];
    if (c->n > 0) {
        int t = q_pop_front(c->q, &c->n);
        int lh = T[t].block_lock;
        /* To the front of the lock queue; woken waiters cannot be
         * overtaken by threads that are merely READY. */
        q_push_front(L[lh].q, &L[lh].n, t);
        T[t].state = K_READY;
        rq_push(t);
    }
    return 0;
}

int k_cond_broadcast(int cond) {
    /* Contract: always returns 0; an unknown/empty condition is a no-op. */
    if (!valid_cond(cond)) return 0;
    kcond_t *c = &C[cond];
    int tmp[K_MAX_THREADS];
    int n = c->n;
    for (int i = 0; i < n; i++) tmp[i] = q_pop_front(c->q, &c->n);
    /* Push front in reverse so the waiters keep their FIFO order at the
     * front of the lock queue. */
    for (int i = n - 1; i >= 0; i--) {
        int t = tmp[i];
        int lh = T[t].block_lock;
        q_push_front(L[lh].q, &L[lh].n, t);
        T[t].state = K_READY;
        rq_push(t);
    }
    return 0;
}

int k_cond_destroy(int cond) {
    if (!valid_cond(cond)) return -K_EINVAL;
    if (C[cond].n > 0) return -K_EBUSY;
    C[cond].used = 0;
    return 0;
}
