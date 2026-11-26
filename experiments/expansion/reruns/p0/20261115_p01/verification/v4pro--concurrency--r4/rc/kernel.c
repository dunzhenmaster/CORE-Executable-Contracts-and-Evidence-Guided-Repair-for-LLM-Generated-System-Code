/*
 * kernel.c - deterministic cooperative kernel (single-threaded, fixed tables).
 *
 * Model (see kernel.h): no real concurrency. k_run(max_steps) drives the
 * system; one step invokes one READY thread's function once. A blocking call
 * that cannot complete yet marks the caller BLOCKED and returns K_PENDING;
 * the thread function returns immediately, and when the thread is woken the
 * kernel invokes it again so it can retry the call.
 *
 * Scheduling: the READY thread that has been READY the longest runs next
 * (FIFO), ties broken by lower tid. A thread that returns from its function,
 * or calls k_yield(), goes to the back of the READY queue (its ready_age is
 * refreshed with a monotonically increasing sequence number).
 */

#include "kernel.h"

/* Blocking kinds recorded per thread. */
#define BLK_NONE 0
#define BLK_LOCK 1
#define BLK_COND 2
#define BLK_JOIN 3

/* Which fixed queue a thread currently sits in (doubly-linked via per-thread
 * link fields; a thread is in at most one queue at a time). */
#define QK_NONE 0
#define QK_LOCK 1
#define QK_COND 2
#define QK_JOIN 3

typedef struct {
    int state;               /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;
    long ready_age;          /* smaller = READY for longer */
    int blk_kind;            /* BLK_* while blocked (or pending cond wait) */
    int blk_obj;             /* lock / cond / join target tid */
    int cv_lock;             /* lock used by a pending cond wait */
    int cv_signalled;        /* cond waiter already moved to its lock's queue */
    int q_kind;              /* QK_* : which queue the thread is in */
    int q_prev, q_next;      /* queue links */
    int jq_head, jq_tail;    /* queue of threads joining this thread */
} kthread_t;

typedef struct {
    int used;
    int owner;               /* tid or K_TID_NONE */
    int q_head, q_tail;      /* FIFO queue of blocked acquirers / signalled waiters */
} klock_t;

typedef struct {
    int used;
    int q_head, q_tail;      /* FIFO queue of waiters */
} kcond_t;

static kthread_t threads[K_MAX_THREADS];
static klock_t locks[K_MAX_LOCKS];
static kcond_t conds[K_MAX_CONDS];

static int current_tid = K_TID_NONE;   /* tid being invoked, K_TID_NONE outside a step */
static long age_seq = 0;               /* monotonic "became READY" sequence */

/* ------------------------------------------------------------------ */
/* Fixed-size doubly linked queues over per-thread link fields.       */
/* ------------------------------------------------------------------ */

static void q_push_tail(int *head, int *tail, int tid) {
    threads[tid].q_prev = *tail;
    threads[tid].q_next = -1;
    if (*tail != -1) {
        threads[*tail].q_next = tid;
    } else {
        *head = tid;
    }
    *tail = tid;
}

static void q_push_front(int *head, int *tail, int tid) {
    threads[tid].q_prev = -1;
    threads[tid].q_next = *head;
    if (*head != -1) {
        threads[*head].q_prev = tid;
    } else {
        *tail = tid;
    }
    *head = tid;
}

static int q_pop_head(int *head, int *tail) {
    int tid = *head;
    if (tid == -1) {
        return -1;
    }
    if (*head == *tail) {
        *head = *tail = -1;
    } else {
        *head = threads[tid].q_next;
        threads[*head].q_prev = -1;
    }
    threads[tid].q_prev = threads[tid].q_next = -1;
    return tid;
}

/* Remove tid from whatever list head/tail describe. tid must be in the list. */
static void q_remove(int *head, int *tail, int tid) {
    if (threads[tid].q_prev == -1 && *head != tid) {
        return; /* not linked */
    }
    if (*head == tid) {
        q_pop_head(head, tail);
        return;
    }
    if (threads[tid].q_prev != -1) {
        threads[threads[tid].q_prev].q_next = threads[tid].q_next;
    }
    if (threads[tid].q_next != -1) {
        threads[threads[tid].q_next].q_prev = threads[tid].q_prev;
    }
    if (*tail == tid) {
        *tail = threads[tid].q_prev;
    }
    threads[tid].q_prev = threads[tid].q_next = -1;
}

/* ------------------------------------------------------------------ */

static int pick_ready(void) {
    int best = K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_READY) {
            if (best == K_TID_NONE ||
                threads[i].ready_age < threads[best].ready_age ||
                (threads[i].ready_age == threads[best].ready_age && i < best)) {
                best = i;
            }
        }
    }
    return best;
}

/* Make tid the owner of `lock` and put it back in the READY queue. The
 * thread must no longer be sitting in any wait queue. */
static void lock_grant(int lock, int tid) {
    locks[lock].owner = tid;
    threads[tid].q_kind = QK_NONE;
    threads[tid].state = K_READY;
    threads[tid].ready_age = ++age_seq;
}

/* Hand ownership of `lock` from its current owner to the longest-waiting
 * queued thread, or free the lock if nobody waits. The woken thread becomes
 * READY and cannot be overtaken by a merely READY thread, because any later
 * acquirer sees the lock owned and queues behind it. */
static void lock_release_internal(int lock) {
    int w = q_pop_head(&locks[lock].q_head, &locks[lock].q_tail);
    if (w != -1) {
        lock_grant(lock, w);
    } else {
        locks[lock].owner = K_TID_NONE;
    }
}

/* Move a condition-variable waiter to the front of its lock's wait queue.
 * It stays BLOCKED there until it actually owns the lock. */
static void cond_enqueue_waiter(int w) {
    int lk = threads[w].cv_lock;
    q_push_front(&locks[lk].q_head, &locks[lk].q_tail, w);
    threads[w].cv_signalled = 1;
    threads[w].q_kind = QK_LOCK;
    threads[w].state = K_BLOCKED;
}

/* If the waiter's lock is free and the waiter is the head of that lock's
 * queue, it acquires the lock immediately and becomes READY. Otherwise it
 * keeps waiting in FIFO order; a later waiter can never overtake it. */
static void cond_take_lock_if_free(int w) {
    int lk = threads[w].cv_lock;
    if (locks[lk].owner == K_TID_NONE && locks[lk].q_head == w) {
        int head = q_pop_head(&locks[lk].q_head, &locks[lk].q_tail);
        lock_grant(lk, head);
    }
}

/* Signal path: longest-waiting waiter goes to the front of its lock's queue;
 * a free lock is acquired now rather than on a later release. */
static void cond_move_waiter(int w) {
    cond_enqueue_waiter(w);
    cond_take_lock_if_free(w);
}

void k_init(void) {
    for (int i = 0; i < K_MAX_THREADS; i++) {
        threads[i].state = K_UNUSED;
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].ready_age = 0;
        threads[i].blk_kind = BLK_NONE;
        threads[i].blk_obj = -1;
        threads[i].cv_lock = -1;
        threads[i].cv_signalled = 0;
        threads[i].q_kind = QK_NONE;
        threads[i].q_prev = threads[i].q_next = -1;
        threads[i].jq_head = threads[i].jq_tail = -1;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].used = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].q_head = locks[i].q_tail = -1;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        conds[i].used = 0;
        conds[i].q_head = conds[i].q_tail = -1;
    }
    current_tid = K_TID_NONE;
    age_seq = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    if (fn == NULL) {
        return K_TID_NONE;
    }
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i].state = K_READY;
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].ready_age = ++age_seq;
            threads[i].blk_kind = BLK_NONE;
            threads[i].blk_obj = -1;
            threads[i].cv_lock = -1;
            threads[i].cv_signalled = 0;
            threads[i].q_kind = QK_NONE;
            threads[i].q_prev = threads[i].q_next = -1;
            threads[i].jq_head = threads[i].jq_tail = -1;
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) {
        return K_UNUSED;
    }
    return threads[tid].state;
}

int k_current(void) {
    return current_tid;
}

int k_run(int max_steps) {
    if (max_steps < 0) {
        return -1;
    }
    int steps = 0;
    while (steps < max_steps) {
        int tid = pick_ready();
        if (tid == K_TID_NONE) {
            break;
        }
        steps++;
        k_thread_fn fn = threads[tid].fn;
        void *arg = threads[tid].arg;
        current_tid = tid;
        fn(arg);
        current_tid = K_TID_NONE;
        /* Returned (or yielded): stays READY, goes to the back of the queue. */
        if (threads[tid].state == K_READY) {
            threads[tid].ready_age = ++age_seq;
        }
    }
    return steps;
}

void k_yield(void) {
    int self = current_tid;
    if (self == K_TID_NONE) {
        return;
    }
    /* Stays READY but goes to the back of the READY queue. */
    threads[self].ready_age = ++age_seq;
}

void k_exit(void) {
    int self = current_tid;
    if (self == K_TID_NONE) {
        return;
    }
    /* Release every lock this thread owns (handoff to queued waiters). */
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (locks[i].used && locks[i].owner == self) {
            lock_release_internal(i);
        }
    }
    /* If it was a signalled cond waiter still queued for its lock, leave
     * that queue. (Threads blocked on a lock/cond/join are never invoked,
     * so this is the only queued-but-running case.) */
    if (threads[self].q_kind == QK_LOCK) {
        int lk = (threads[self].blk_kind == BLK_COND)
                     ? threads[self].cv_lock
                     : threads[self].blk_obj;
        q_remove(&locks[lk].q_head, &locks[lk].q_tail, self);
    }
    threads[self].state = K_EXITED;
    threads[self].blk_kind = BLK_NONE;
    threads[self].cv_signalled = 0;
    threads[self].q_kind = QK_NONE;
    /* Wake every thread blocked in k_join on this one. */
    int j;
    while ((j = q_pop_head(&threads[self].jq_head, &threads[self].jq_tail)) != -1) {
        threads[j].q_kind = QK_NONE;
        threads[j].blk_kind = BLK_NONE;
        threads[j].state = K_READY;
        threads[j].ready_age = ++age_seq;
    }
}

int k_join(int tid) {
    int self = current_tid;
    if (self == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (tid < 0 || tid >= K_MAX_THREADS || threads[tid].state == K_UNUSED) {
        return -K_EINVAL;
    }
    if (tid == self) {
        return -K_EINVAL;
    }
    if (threads[tid].state == K_EXITED) {
        return 0;
    }
    threads[self].blk_kind = BLK_JOIN;
    threads[self].blk_obj = tid;
    q_push_tail(&threads[tid].jq_head, &threads[tid].jq_tail, self);
    threads[self].q_kind = QK_JOIN;
    threads[self].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void) {
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].used) {
            locks[i].used = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].q_head = locks[i].q_tail = -1;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    int self = current_tid;
    if (self == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used) {
        return -K_EINVAL;
    }
    if (locks[lock].owner == self) {
        /* Handoff already made this thread the owner: the retried call
         * completes. */
        if (threads[self].blk_kind == BLK_LOCK) {
            threads[self].blk_kind = BLK_NONE;
        }
        return 0;
    }
    if (locks[lock].owner == K_TID_NONE && locks[lock].q_head == -1) {
        locks[lock].owner = self;
        return 0;
    }
    /* Queue in FIFO order of arrival. */
    q_push_tail(&locks[lock].q_head, &locks[lock].q_tail, self);
    threads[self].q_kind = QK_LOCK;
    threads[self].blk_kind = BLK_LOCK;
    threads[self].blk_obj = lock;
    threads[self].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    int self = current_tid;
    if (self == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used) {
        return -K_EINVAL;
    }
    if (locks[lock].owner != self) {
        return -K_EPERM;
    }
    lock_release_internal(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used) {
        return -K_EINVAL;
    }
    if (locks[lock].owner != K_TID_NONE || locks[lock].q_head != -1) {
        return -K_EBUSY;
    }
    locks[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used) {
        return K_TID_NONE;
    }
    return locks[lock].owner;
}

int k_cond_create(void) {
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].used) {
            conds[i].used = 1;
            conds[i].q_head = conds[i].q_tail = -1;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    int self = current_tid;
    if (self == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].used) {
        return -K_EINVAL;
    }
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used) {
        return -K_EINVAL;
    }
    /* A signalled waiter whose wait has completed: it owns the lock again. */
    if (threads[self].blk_kind == BLK_COND && threads[self].cv_signalled &&
        threads[self].blk_obj == cond && threads[self].cv_lock == lock &&
        locks[lock].owner == self) {
        threads[self].blk_kind = BLK_NONE;
        threads[self].cv_signalled = 0;
        return 0;
    }
    /* A signalled waiter retrying before the lock was handed back: block
     * again, keeping its (front) place in the lock's queue. */
    if (threads[self].blk_kind == BLK_COND && threads[self].cv_signalled &&
        threads[self].blk_obj == cond && threads[self].cv_lock == lock &&
        threads[self].q_kind == QK_LOCK) {
        threads[self].state = K_BLOCKED;
        return K_PENDING;
    }
    /* First call: must own the lock. Release it and block on the cond. */
    if (locks[lock].owner != self) {
        return -K_EINVAL;
    }
    lock_release_internal(lock);
    threads[self].blk_kind = BLK_COND;
    threads[self].blk_obj = cond;
    threads[self].cv_lock = lock;
    threads[self].cv_signalled = 0;
    q_push_tail(&conds[cond].q_head, &conds[cond].q_tail, self);
    threads[self].q_kind = QK_COND;
    threads[self].state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond) {
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].used) {
        return -K_EINVAL;
    }
    int w = q_pop_head(&conds[cond].q_head, &conds[cond].q_tail);
    if (w == -1) {
        return 0;
    }
    /* Move the longest-waiting waiter to the front of its lock's queue. It
     * remains BLOCKED until it owns the lock; a free lock is acquired now. */
    cond_move_waiter(w);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].used) {
        return -K_EINVAL;
    }
    int waiters[K_MAX_THREADS];
    int n = 0;
    int w;
    while ((w = q_pop_head(&conds[cond].q_head, &conds[cond].q_tail)) != -1) {
        waiters[n++] = w;
    }
    /* Insert at the front in reverse FIFO order so that, for waiters of the
     * same lock, the longest-waiting waiter ends up at the very front; they
     * all remain BLOCKED until they hold the lock. */
    for (int i = n - 1; i >= 0; i--) {
        cond_enqueue_waiter(waiters[i]);
    }
    /* Hand a free lock to the queue head only, scanning in FIFO order: at
     * most one waiter per lock becomes READY, and it is the longest-waiting
     * one. Later waiters stay queued behind it. */
    for (int i = 0; i < n; i++) {
        cond_take_lock_if_free(waiters[i]);
    }
    return 0;
}

int k_cond_destroy(int cond) {
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].used) {
        return -K_EINVAL;
    }
    if (conds[cond].q_head != -1) {
        return -K_EBUSY;
    }
    conds[cond].used = 0;
    return 0;
}
