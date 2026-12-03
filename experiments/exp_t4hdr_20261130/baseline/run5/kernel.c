#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in the fixed tables below (no allocator, no threads,
 * no signals). A step invokes one READY thread function once; blocking calls
 * return K_PENDING and the caller's function must return immediately.
 *
 * A blocking call is recognised as "already completed" when the thread is
 * invoked again:
 *   - lock acquire: the kernel hands ownership over before making the thread
 *     READY again, so a re-entry that finds itself the owner returns 0.
 *   - cond wait: the thread remembers the (cond, lock) pair it waited on; the
 *     kernel grants the lock before making it READY, so re-entry returns 0.
 *   - join: the kernel sets join_ok when the target exits, so re-entry
 *     returns 0 even if the target's slot has been reused meanwhile.
 */

/* Internal thread states; ST_RUNNING is reported as K_READY by k_state(). */
#define ST_UNUSED  0
#define ST_READY   1
#define ST_BLOCKED 2
#define ST_EXITED  3
#define ST_RUNNING 4

/* What a blocked thread is waiting for. */
#define BK_NONE 0
#define BK_LOCK 1
#define BK_COND 2
#define BK_JOIN 3

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
    unsigned long ready_seq; /* age in the READY queue; smaller is older */
    int block_kind;
    int join_target;
    int join_ok;
    int cond_retry_cond;
    int cond_retry_lock;
} kthread_t;

typedef struct {
    int used;
    int owner;
    int q[K_MAX_THREADS];
    int qn;
} klock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];
    int qn;
} kcond_t;

static kthread_t g_threads[K_MAX_THREADS];
static klock_t g_locks[K_MAX_LOCKS];
static kcond_t g_conds[K_MAX_CONDS];
static unsigned long g_seq; /* monotonically increasing readiness stamp */
static int g_current;
static int g_in_step;

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static int tid_valid(int tid) {
    return tid >= 0 && tid < K_MAX_THREADS;
}

static int lock_valid(int lock) {
    return lock >= 0 && lock < K_MAX_LOCKS && g_locks[lock].used;
}

static int cond_valid(int cond) {
    return cond >= 0 && cond < K_MAX_CONDS && g_conds[cond].used;
}

static int cur_tid(void) {
    return g_in_step ? g_current : K_TID_NONE;
}

static void q_push_back(int *q, int *qn, int val) {
    if (*qn >= K_MAX_THREADS) return;
    q[*qn] = val;
    (*qn)++;
}

static void q_insert_front(int *q, int *qn, int val) {
    int i;
    if (*qn >= K_MAX_THREADS) return;
    for (i = *qn; i > 0; i--) q[i] = q[i - 1];
    q[0] = val;
    (*qn)++;
}

static void q_pop_front(int *q, int *qn) {
    int i;
    if (*qn <= 0) return;
    for (i = 0; i + 1 < *qn; i++) q[i] = q[i + 1];
    (*qn)--;
}

/* Mark a thread runnable; it goes to the back of the READY queue. */
static void make_ready(int tid) {
    g_threads[tid].state = ST_READY;
    g_threads[tid].ready_seq = ++g_seq;
    g_threads[tid].block_kind = BK_NONE;
}

/* Hand the lock to the longest-waiting queued thread, if it is free. */
static void lock_grant_next(int lock) {
    klock_t *L = &g_locks[lock];
    int nt;

    if (L->owner != K_TID_NONE || L->qn <= 0) return;
    nt = L->q[0];
    q_pop_front(L->q, &L->qn);
    L->owner = nt;
    make_ready(nt);
}

/* Drop the caller's ownership and pass it on. */
static void lock_release_internal(int lock) {
    g_locks[lock].owner = K_TID_NONE;
    lock_grant_next(lock);
}

/* ------------------------------------------------------------------ */
/* lifecycle                                                           */
/* ------------------------------------------------------------------ */

void k_init(void) {
    int i, j;

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].state = ST_UNUSED;
        g_threads[i].fn = 0;
        g_threads[i].arg = 0;
        g_threads[i].ready_seq = 0;
        g_threads[i].block_kind = BK_NONE;
        g_threads[i].join_target = K_TID_NONE;
        g_threads[i].join_ok = 0;
        g_threads[i].cond_retry_cond = K_HANDLE_NONE;
        g_threads[i].cond_retry_lock = K_HANDLE_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].qn = 0;
        for (j = 0; j < K_MAX_THREADS; j++) g_locks[i].q[j] = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].qn = 0;
        for (j = 0; j < K_MAX_THREADS; j++) g_conds[i].q[j] = K_TID_NONE;
    }
    g_seq = 0;
    g_current = K_TID_NONE;
    g_in_step = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int i;

    if (fn == 0) return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == ST_UNUSED || g_threads[i].state == ST_EXITED) {
            g_threads[i].state = ST_READY;
            g_threads[i].fn = fn;
            g_threads[i].arg = arg;
            g_threads[i].ready_seq = ++g_seq;
            g_threads[i].block_kind = BK_NONE;
            g_threads[i].join_target = K_TID_NONE;
            g_threads[i].join_ok = 0;
            g_threads[i].cond_retry_cond = K_HANDLE_NONE;
            g_threads[i].cond_retry_lock = K_HANDLE_NONE;
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (!tid_valid(tid)) return K_UNUSED;
    switch (g_threads[tid].state) {
    case ST_READY:
    case ST_RUNNING:
        return K_READY;
    case ST_BLOCKED:
        return K_BLOCKED;
    case ST_EXITED:
        return K_EXITED;
    default:
        return K_UNUSED;
    }
}

int k_current(void) {
    return g_in_step ? g_current : K_TID_NONE;
}

/* ------------------------------------------------------------------ */
/* scheduling                                                          */
/* ------------------------------------------------------------------ */

static int pick_next(void) {
    int i, pick = K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state != ST_READY) continue;
        if (pick == K_TID_NONE) {
            pick = i;
        } else if (g_threads[i].ready_seq < g_threads[pick].ready_seq) {
            pick = i;
        } else if (g_threads[i].ready_seq == g_threads[pick].ready_seq && i < pick) {
            pick = i;
        }
    }
    return pick;
}

int k_run(int max_steps) {
    int steps = 0;
    int saved_current;
    int saved_in_step;

    if (max_steps < 0) return -1;

    saved_current = g_current;
    saved_in_step = g_in_step;

    while (steps < max_steps) {
        int pick = pick_next();
        if (pick == K_TID_NONE) break;

        g_threads[pick].state = ST_RUNNING;
        g_current = pick;
        g_in_step = 1;

        g_threads[pick].fn(g_threads[pick].arg);

        g_current = saved_current;
        g_in_step = saved_in_step;

        if (g_threads[pick].state == ST_RUNNING) {
            /* returned normally: it stays READY, at the back of the queue */
            g_threads[pick].state = ST_READY;
            g_threads[pick].ready_seq = ++g_seq;
        }
        steps++;
    }
    return steps;
}

void k_yield(void) {
    int t;

    if (!g_in_step) return;
    t = g_current;
    if (!tid_valid(t)) return;
    if (g_threads[t].state != ST_RUNNING) return;
    g_threads[t].state = ST_READY;
    g_threads[t].ready_seq = ++g_seq;
}

void k_exit(void) {
    int t, i;

    if (!g_in_step) return;
    t = g_current;
    if (!tid_valid(t)) return;
    if (g_threads[t].state != ST_RUNNING) return;

    /* Do not leave locks stuck in the hands of a dead thread. */
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (g_locks[i].used && g_locks[i].owner == t) lock_release_internal(i);
    }

    g_threads[t].state = ST_EXITED;
    g_threads[t].fn = 0;
    g_threads[t].arg = 0;
    g_threads[t].block_kind = BK_NONE;

    /* Wake everybody that was waiting for this thread. */
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == ST_BLOCKED && g_threads[i].block_kind == BK_JOIN &&
            g_threads[i].join_target == t) {
            g_threads[i].join_ok = 1;
            make_ready(i);
        }
    }
}

int k_join(int tid) {
    int cur, t;

    if (!tid_valid(tid)) return -K_EINVAL;
    cur = cur_tid();
    if (cur == tid) return -K_EINVAL;

    if (cur != K_TID_NONE) {
        t = cur;
        if (g_threads[t].join_ok && g_threads[t].join_target == tid) {
            g_threads[t].join_ok = 0;
            g_threads[t].join_target = K_TID_NONE;
            return 0;
        }
    }

    if (g_threads[tid].state == ST_UNUSED) return -K_EINVAL;
    if (g_threads[tid].state == ST_EXITED) return 0;

    if (cur == K_TID_NONE) return K_PENDING; /* nobody to block */

    g_threads[cur].join_target = tid;
    g_threads[cur].join_ok = 0;
    g_threads[cur].block_kind = BK_JOIN;
    g_threads[cur].state = ST_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void) {
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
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
    int cur;
    klock_t *L;

    if (!lock_valid(lock)) return -K_EINVAL;
    cur = cur_tid();
    if (cur == K_TID_NONE) return -K_EINVAL;

    L = &g_locks[lock];
    if (L->owner == cur) return 0; /* either a re-entry or re-acquire */
    if (L->owner == K_TID_NONE && L->qn == 0) {
        L->owner = cur;
        return 0;
    }

    q_push_back(L->q, &L->qn, cur);
    g_threads[cur].block_kind = BK_LOCK;
    g_threads[cur].state = ST_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    int cur;

    if (!lock_valid(lock)) return -K_EINVAL;
    cur = cur_tid();
    if (cur == K_TID_NONE || g_locks[lock].owner != cur) return -K_EPERM;

    lock_release_internal(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    int i;

    if (!lock_valid(lock)) return -K_EINVAL;
    if (g_locks[lock].owner != K_TID_NONE || g_locks[lock].qn > 0) return -K_EBUSY;
    /* A condition waiter queued to re-acquire this lock counts as a user. */
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == ST_BLOCKED && g_threads[i].block_kind == BK_COND &&
            g_threads[i].cond_retry_lock == lock) {
            return -K_EBUSY;
        }
    }
    g_locks[lock].used = 0;
    g_locks[lock].owner = K_TID_NONE;
    g_locks[lock].qn = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_valid(lock)) return K_TID_NONE;
    return g_locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void) {
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    int cur;
    kthread_t *T;

    if (!cond_valid(cond) || !lock_valid(lock)) return -K_EINVAL;
    cur = cur_tid();
    if (cur == K_TID_NONE) return -K_EINVAL;

    T = &g_threads[cur];
    if (T->cond_retry_cond == cond && T->cond_retry_lock == lock) {
        /* Woken again: the kernel handed the lock back before this step. */
        T->cond_retry_cond = K_HANDLE_NONE;
        T->cond_retry_lock = K_HANDLE_NONE;
        return 0;
    }

    if (g_locks[lock].owner != cur) return -K_EINVAL;

    T->cond_retry_cond = cond;
    T->cond_retry_lock = lock;
    q_push_back(g_conds[cond].q, &g_conds[cond].qn, cur);
    T->block_kind = BK_COND;
    T->state = ST_BLOCKED;

    /* Release the lock; the longest waiter, if any, takes over at once. */
    lock_release_internal(lock);
    return K_PENDING;
}

int k_cond_signal(int cond) {
    int w, lk;

    if (!cond_valid(cond)) return 0;
    if (g_conds[cond].qn <= 0) return 0;

    w = g_conds[cond].q[0];
    q_pop_front(g_conds[cond].q, &g_conds[cond].qn);

    lk = g_threads[w].cond_retry_lock;
    if (!lock_valid(lk)) {
        make_ready(w); /* defensive: the lock vanished */
        return 0;
    }
    /* Front of the lock's queue: it cannot be overtaken by READY threads. */
    q_insert_front(g_locks[lk].q, &g_locks[lk].qn, w);
    lock_grant_next(lk);
    return 0;
}

int k_cond_broadcast(int cond) {
    int i, w, lk;

    if (!cond_valid(cond)) return 0;
    if (g_conds[cond].qn <= 0) return 0;

    /* Reverse order with front insertion keeps FIFO order per lock. */
    for (i = g_conds[cond].qn - 1; i >= 0; i--) {
        w = g_conds[cond].q[i];
        lk = g_threads[w].cond_retry_lock;
        if (!lock_valid(lk)) {
            make_ready(w);
            continue;
        }
        q_insert_front(g_locks[lk].q, &g_locks[lk].qn, w);
    }
    g_conds[cond].qn = 0;

    /* Now that the queues are ordered, hand over every free lock. */
    for (lk = 0; lk < K_MAX_LOCKS; lk++) {
        if (g_locks[lk].used) lock_grant_next(lk);
    }
    return 0;
}

int k_cond_destroy(int cond) {
    if (!cond_valid(cond)) return -K_EINVAL;
    if (g_conds[cond].qn > 0) return -K_EBUSY;
    g_conds[cond].used = 0;
    g_conds[cond].qn = 0;
    return 0;
}
