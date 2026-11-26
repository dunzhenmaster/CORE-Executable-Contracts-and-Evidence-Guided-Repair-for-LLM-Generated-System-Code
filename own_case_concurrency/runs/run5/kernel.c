/*
 * Deterministic cooperative kernel.
 *
 * All state lives in fixed tables below; no dynamic allocation, no threads,
 * no signals.  A "step" is one invocation of a READY thread function; the
 * caller drives steps with k_run().
 */

#include "kernel.h"

/* ---------------------------------------------------------------- tables */

/* Pending blocking operation recorded for a thread. */
#define PEND_NONE 0
#define PEND_LOCK 1 /* waiting to acquire a lock            */
#define PEND_COND 2 /* waiting on a condition variable      */
#define PEND_JOIN 3 /* waiting for another thread to exit   */

typedef struct {
    int state;        /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;

    int pend_kind;    /* PEND_* */
    int pend_handle;  /* lock/cond handle, or target tid for JOIN  */
    int pend_lock;    /* lock accompanying a COND wait             */
    int settled;      /* pending op finished: the retry returns 0  */
    int wait_seq;     /* age stamp, used for FIFO wakeup order     */
    int in_rq;        /* present in the READY queue                */
} kthread_t;

typedef struct {
    int used;
    int owner;                 /* tid or K_TID_NONE */
    int q[K_MAX_THREADS];      /* FIFO of waiters   */
    int qlen;
} klock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];      /* FIFO of waiters   */
    int qlen;
} kcond_t;

static kthread_t threads[K_MAX_THREADS];
static klock_t   locks[K_MAX_LOCKS];
static kcond_t   conds[K_MAX_CONDS];

static int rq[K_MAX_THREADS];  /* READY queue, rq[0] runs next */
static int rq_len;
static int current_tid;        /* tid being invoked, or K_TID_NONE */
static int seq_counter;

/* ------------------------------------------------------------ ready queue */

static void rq_push_back(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) return;
    if (threads[tid].in_rq) return;              /* never queue twice */
    if (rq_len >= K_MAX_THREADS) return;
    rq[rq_len++] = tid;
    threads[tid].in_rq = 1;
}

static int rq_pop_front(void) {
    int tid;
    int i;
    if (rq_len <= 0) return K_TID_NONE;
    tid = rq[0];
    for (i = 1; i < rq_len; i++) rq[i - 1] = rq[i];
    rq_len--;
    threads[tid].in_rq = 0;
    return tid;
}

static void rq_remove(int tid) {
    int w = 0, i;
    for (i = 0; i < rq_len; i++)
        if (rq[i] != tid) rq[w++] = rq[i];
    rq_len = w;
    threads[tid].in_rq = 0;
}

/* ----------------------------------------------------------- lock queues */

static int lock_valid(int h) {
    return h >= 0 && h < K_MAX_LOCKS && locks[h].used;
}

static void lq_push_back(int lk, int tid) {
    if (locks[lk].qlen >= K_MAX_THREADS) return;
    locks[lk].q[locks[lk].qlen++] = tid;
}

static void lq_push_front(int lk, int tid) {
    int i;
    if (locks[lk].qlen >= K_MAX_THREADS) return;
    for (i = locks[lk].qlen; i > 0; i--) locks[lk].q[i] = locks[lk].q[i - 1];
    locks[lk].q[0] = tid;
    locks[lk].qlen++;
}

static int lq_pop_front(int lk) {
    int tid, i;
    if (locks[lk].qlen <= 0) return K_TID_NONE;
    tid = locks[lk].q[0];
    for (i = 1; i < locks[lk].qlen; i++) locks[lk].q[i - 1] = locks[lk].q[i];
    locks[lk].qlen--;
    return tid;
}

/* Hand ownership to `tid` and make it runnable again. */
static void lock_grant_to(int lk, int tid) {
    locks[lk].owner = tid;
    threads[tid].settled = 1;
    threads[tid].state = K_READY;
    threads[tid].wait_seq = ++seq_counter;
    rq_push_back(tid);
}

/* Wake joiners of `tid`, oldest first. */
static void wake_joiners(int tid) {
    for (;;) {
        int best = K_TID_NONE, i;
        for (i = 0; i < K_MAX_THREADS; i++) {
            kthread_t *t = &threads[i];
            if (t->state == K_BLOCKED && t->pend_kind == PEND_JOIN &&
                t->pend_handle == tid && !t->settled) {
                if (best == K_TID_NONE || t->wait_seq < threads[best].wait_seq)
                    best = i;
            }
        }
        if (best == K_TID_NONE) break;
        threads[best].settled = 1;
        threads[best].state = K_READY;
        threads[best].wait_seq = ++seq_counter;
        rq_push_back(best);
    }
}

/* Drop `owner`'s hold on the lock, passing it to the longest waiter. */
static void lock_release_internal(int lk) {
    int next = lq_pop_front(lk);
    if (next != K_TID_NONE) {
        lock_grant_to(lk, next);
    } else {
        locks[lk].owner = K_TID_NONE;
    }
}

/* If a lock is free but still has waiters (only reachable through a
 * signal without a holder) hand it to the head of the queue. */
static void lock_grant_head_if_free(int lk) {
    if (lock_valid(lk) && locks[lk].owner == K_TID_NONE && locks[lk].qlen > 0) {
        int tid = lq_pop_front(lk);
        lock_grant_to(lk, tid);
    }
}

/* -------------------------------------------------------------- lifecycle */

void k_init(void) {
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        threads[i].state = K_UNUSED;
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].pend_kind = PEND_NONE;
        threads[i].pend_handle = K_HANDLE_NONE;
        threads[i].pend_lock = K_HANDLE_NONE;
        threads[i].settled = 0;
        threads[i].wait_seq = 0;
        threads[i].in_rq = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].used = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].qlen = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        conds[i].used = 0;
        conds[i].qlen = 0;
    }
    rq_len = 0;
    current_tid = K_TID_NONE;
    seq_counter = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int i;
    if (fn == NULL) return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            kthread_t *t = &threads[i];
            t->state = K_READY;
            t->fn = fn;
            t->arg = arg;
            t->pend_kind = PEND_NONE;
            t->pend_handle = K_HANDLE_NONE;
            t->pend_lock = K_HANDLE_NONE;
            t->settled = 0;
            t->in_rq = 0;
            t->wait_seq = ++seq_counter;
            rq_push_back(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return threads[tid].state;
}

int k_current(void) {
    return current_tid;
}

int k_run(int max_steps) {
    int steps = 0;
    if (max_steps < 0) return -1;
    while (steps < max_steps) {
        int tid = rq_pop_front();
        if (tid == K_TID_NONE) break;
        if (threads[tid].state != K_READY) continue; /* stale entry */
        current_tid = tid;
        threads[tid].fn(threads[tid].arg);
        current_tid = K_TID_NONE;
        if (threads[tid].state == K_READY) rq_push_back(tid);
        steps++;
    }
    return steps;
}

void k_yield(void) {
    /* The caller stays READY; when its function returns k_run() puts it at
     * the back of the READY queue, which is exactly "give up the rest of the
     * turn".  Nothing else to do in a one-invocation-per-step model. */
}

void k_exit(void) {
    int tid = current_tid;
    if (tid == K_TID_NONE) return;
    threads[tid].state = K_EXITED;
    threads[tid].pend_kind = PEND_NONE;
    threads[tid].pend_handle = K_HANDLE_NONE;
    threads[tid].settled = 0;
    rq_remove(tid);
    wake_joiners(tid);
}

int k_join(int tid) {
    kthread_t *t;
    if (tid < 0 || tid >= K_MAX_THREADS) return -K_EINVAL;
    if (current_tid == K_TID_NONE) return -K_EINVAL;
    if (tid == current_tid) return -K_EINVAL;
    if (threads[tid].state == K_UNUSED) return -K_EINVAL;
    if (threads[tid].state == K_EXITED) return 0;

    t = &threads[current_tid];
    if (t->pend_kind == PEND_JOIN && t->settled && t->pend_handle == tid) {
        t->pend_kind = PEND_NONE;
        t->settled = 0;
        return 0;
    }
    t->pend_kind = PEND_JOIN;
    t->pend_handle = tid;
    t->settled = 0;
    t->wait_seq = ++seq_counter;
    t->state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ locks */

int k_lock_create(void) {
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].used) {
            locks[i].used = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    kthread_t *t;
    if (!lock_valid(lock)) return -K_EINVAL;
    if (current_tid == K_TID_NONE) return -K_EINVAL;

    t = &threads[current_tid];
    /* Retry of a call that completed while we were blocked. */
    if (t->pend_kind == PEND_LOCK && t->settled && t->pend_handle == lock) {
        t->pend_kind = PEND_NONE;
        t->settled = 0;
        return 0;
    }
    if (locks[lock].owner == current_tid) return 0;
    if (locks[lock].owner == K_TID_NONE) {
        locks[lock].owner = current_tid;
        return 0;
    }
    t->pend_kind = PEND_LOCK;
    t->pend_handle = lock;
    t->settled = 0;
    t->wait_seq = ++seq_counter;
    t->state = K_BLOCKED;
    lq_push_back(lock, current_tid);
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (!lock_valid(lock)) return -K_EINVAL;
    if (current_tid == K_TID_NONE) return -K_EPERM;
    if (locks[lock].owner != current_tid) return -K_EPERM;
    lock_release_internal(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (!lock_valid(lock)) return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].qlen > 0) return -K_EBUSY;
    locks[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_valid(lock)) return K_TID_NONE;
    return locks[lock].owner;
}

/* ---------------------------------------------------- condition variables */

static int cond_valid(int h) {
    return h >= 0 && h < K_MAX_CONDS && conds[h].used;
}

int k_cond_create(void) {
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].used) {
            conds[i].used = 1;
            conds[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    kthread_t *t;
    if (!cond_valid(cond) || !lock_valid(lock)) return -K_EINVAL;
    if (current_tid == K_TID_NONE) return -K_EINVAL;

    t = &threads[current_tid];
    /* Retry of a wait that has already been completed (lock granted). */
    if (t->pend_kind == PEND_COND && t->settled && t->pend_handle == cond) {
        t->pend_kind = PEND_NONE;
        t->settled = 0;
        return 0;
    }
    if (locks[lock].owner != current_tid) return -K_EINVAL;

    /* Queue up on the condition first, then drop the lock. */
    if (conds[cond].qlen < K_MAX_THREADS)
        conds[cond].q[conds[cond].qlen++] = current_tid;
    t->pend_kind = PEND_COND;
    t->pend_handle = cond;
    t->pend_lock = lock;
    t->settled = 0;
    t->wait_seq = ++seq_counter;
    t->state = K_BLOCKED;
    lock_release_internal(lock);
    return K_PENDING;
}

int k_cond_signal(int cond) {
    int tid, lk, i;
    if (!cond_valid(cond)) return 0;
    if (conds[cond].qlen <= 0) return 0;

    tid = conds[cond].q[0];
    for (i = 1; i < conds[cond].qlen; i++) conds[cond].q[i - 1] = conds[cond].q[i];
    conds[cond].qlen--;

    lk = threads[tid].pend_lock;
    if (lock_valid(lk)) {
        lq_push_front(lk, tid);      /* front of the lock queue */
        threads[tid].settled = 1;    /* the wait is over ...    */
        threads[tid].state = K_BLOCKED; /* ... but the lock is not held yet */
        lock_grant_head_if_free(lk);
    } else {
        threads[tid].settled = 1;
        threads[tid].state = K_READY;
        threads[tid].wait_seq = ++seq_counter;
        rq_push_back(tid);
    }
    return 0;
}

int k_cond_broadcast(int cond) {
    int waiters[K_MAX_THREADS];
    int n, i, lk;
    if (!cond_valid(cond)) return 0;
    n = conds[cond].qlen;
    if (n <= 0) return 0;

    for (i = 0; i < n; i++) waiters[i] = conds[cond].q[i];
    conds[cond].qlen = 0;

    /* Prepend the waiters to their lock queue, keeping FIFO order. */
    for (i = n - 1; i >= 0; i--) {
        int tid = waiters[i];
        lk = threads[tid].pend_lock;
        if (lock_valid(lk)) {
            lq_push_front(lk, tid);
            threads[tid].settled = 1;
            threads[tid].state = K_BLOCKED;
        } else {
            threads[tid].settled = 1;
            threads[tid].state = K_READY;
            threads[tid].wait_seq = ++seq_counter;
            rq_push_back(tid);
        }
    }
    for (lk = 0; lk < K_MAX_LOCKS; lk++) lock_grant_head_if_free(lk);
    return 0;
}

int k_cond_destroy(int cond) {
    if (!cond_valid(cond)) return -K_EINVAL;
    if (conds[cond].qlen > 0) return -K_EBUSY;
    conds[cond].used = 0;
    return 0;
}
