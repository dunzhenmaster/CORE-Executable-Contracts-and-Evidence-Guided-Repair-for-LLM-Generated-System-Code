#include "kernel.h"

/*
 * Deterministic cooperative kernel. All state lives in fixed-size static
 * tables; there is no allocator, no real threading, no I/O.
 *
 * Scheduling: a single FIFO ready queue of tids. The running tid is removed
 * from the queue for the duration of one step; if it is still READY when its
 * function returns (normal return or k_yield), it is appended to the back.
 *
 * Blocking model: a blocking call records why the thread is blocked, sets the
 * thread K_BLOCKED (or, for a cond-woken waiter, keeps it READY on the lock
 * queue) and returns K_PENDING. The thread function returns and the same call
 * is retried on a later invocation, where it completes with 0.
 */

typedef enum {
    KB_NONE = 0,   /* not blocked */
    KB_LOCK,       /* BLOCKED on a lock's waiter queue */
    KB_COND,       /* BLOCKED on a condition's waiter queue */
    KB_COND_LOCK,  /* woken from a cond: READY, parked at the front of a lock queue */
    KB_JOIN        /* BLOCKED waiting for another thread to exit */
} kblock_t;

typedef struct {
    int         state;       /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void       *arg;
    kblock_t    block;       /* reason / phase of the pending blocking call */
    int         block_lock;  /* lock handle for KB_LOCK / KB_COND / KB_COND_LOCK */
    int         block_cond;  /* cond handle for KB_COND */
    int         block_join;  /* target tid for KB_JOIN */
} kthread_t;

typedef struct {
    int used;
    int owner;                       /* tid, or K_TID_NONE */
    int q[K_MAX_THREADS];            /* FIFO waiter tids (KB_LOCK and KB_COND_LOCK) */
    int qn;
} klock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];            /* FIFO waiter tids (KB_COND) */
    int qn;
} kcond_t;

static kthread_t k_threads[K_MAX_THREADS];
static klock_t   k_locks[K_MAX_LOCKS];
static kcond_t   k_conds[K_MAX_CONDS];

static int k_ready[K_MAX_THREADS];  /* FIFO ready queue */
static int k_ready_n;
static int cur_tid;                 /* tid running in the current step, or K_TID_NONE */

/* ---- small integer FIFO helpers ---------------------------------------- */

static int q_contains(const int *q, int n, int tid) {
    int i;
    for (i = 0; i < n; i++) {
        if (q[i] == tid) return 1;
    }
    return 0;
}

static void q_push_back(int *q, int *n, int tid) {
    q[(*n)++] = tid;
}

static void q_push_front(int *q, int *n, int tid) {
    int i;
    for (i = *n; i > 0; i--) {
        q[i] = q[i - 1];
    }
    q[0] = tid;
    (*n)++;
}

static int q_pop_front(int *q, int *n) {
    int tid = q[0];
    int i;
    for (i = 1; i < *n; i++) {
        q[i - 1] = q[i];
    }
    (*n)--;
    return tid;
}

static void q_remove(int *q, int *n, int tid) {
    int i, j;
    for (i = 0, j = 0; i < *n; i++) {
        if (q[i] != tid) {
            q[j++] = q[i];
        }
    }
    *n = j;
}

static void ready_push(int tid) {
    if (!q_contains(k_ready, k_ready_n, tid)) {
        q_push_back(k_ready, &k_ready_n, tid);
    }
}

static int ready_pop(void) {
    return q_pop_front(k_ready, &k_ready_n);
}

static int lock_valid(int lock) {
    return lock >= 0 && lock < K_MAX_LOCKS && k_locks[lock].used;
}

static int cond_valid(int cond) {
    return cond >= 0 && cond < K_MAX_CONDS && k_conds[cond].used;
}

/*
 * Release the current owner's hold on a lock and transfer ownership directly
 * to the longest-waiting queued thread. A BLOCKED acquirer is made READY; a
 * cond-woken waiter is already READY and simply keeps its KB_COND_LOCK marker
 * so its retried k_cond_wait() completes once it observes ownership.
 */
static void lock_handoff(int lock) {
    klock_t *lk = &k_locks[lock];

    if (lk->qn == 0) {
        lk->owner = K_TID_NONE;
        return;
    }

    int tid = q_pop_front(lk->q, &lk->qn);
    lk->owner = tid;

    if (k_threads[tid].state == K_BLOCKED) {
        k_threads[tid].state = K_READY;
        if (k_threads[tid].block == KB_LOCK) {
            k_threads[tid].block = KB_NONE;
        }
        /* KB_COND_LOCK: marker retained until k_cond_wait() returns 0 */
        ready_push(tid);
    }
}

/*
 * Wake one condition waiter: it becomes READY and is parked at the front of
 * its lock's queue so no merely-READY acquirer can overtake it. If the lock
 * is currently unowned there is no release to wait for, so ownership is
 * granted immediately; this keeps the invariant that an unowned lock has an
 * empty queue.
 */
static void wake_cond_waiter(int tid) {
    int lock = k_threads[tid].block_lock;
    klock_t *lk = &k_locks[lock];

    k_threads[tid].block = KB_COND_LOCK;
    k_threads[tid].state = K_READY;

    if (lk->owner == K_TID_NONE) {
        lk->owner = tid;
    } else {
        q_push_front(lk->q, &lk->qn, tid);
    }
    ready_push(tid);
}

/* ---- lifecycle ---------------------------------------------------------- */

void k_init(void) {
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        k_threads[i].state      = K_UNUSED;
        k_threads[i].fn         = 0;
        k_threads[i].arg        = 0;
        k_threads[i].block      = KB_NONE;
        k_threads[i].block_lock = K_HANDLE_NONE;
        k_threads[i].block_cond = K_HANDLE_NONE;
        k_threads[i].block_join = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        k_locks[i].used  = 0;
        k_locks[i].owner = K_TID_NONE;
        k_locks[i].qn    = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        k_conds[i].used = 0;
        k_conds[i].qn   = 0;
    }
    k_ready_n = 0;
    cur_tid = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int tid;

    if (fn == 0) {
        return K_TID_NONE;
    }
    /* Lowest free tid: spawn order then matches tid order, which also gives
     * the required lower-tid tie break for equal ready ages. */
    for (tid = 0; tid < K_MAX_THREADS; tid++) {
        if (k_threads[tid].state == K_UNUSED) {
            k_threads[tid].state      = K_READY;
            k_threads[tid].fn         = fn;
            k_threads[tid].arg        = arg;
            k_threads[tid].block      = KB_NONE;
            k_threads[tid].block_lock = K_HANDLE_NONE;
            k_threads[tid].block_cond = K_HANDLE_NONE;
            k_threads[tid].block_join = K_TID_NONE;
            ready_push(tid);
            return tid;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) {
        return K_UNUSED;
    }
    return k_threads[tid].state;
}

int k_current(void) {
    return cur_tid;
}

int k_run(int max_steps) {
    int executed = 0;

    if (max_steps < 0) {
        return -1;
    }

    while (executed < max_steps && k_ready_n > 0) {
        int tid = ready_pop();

        cur_tid = tid;
        k_threads[tid].fn(k_threads[tid].arg);
        cur_tid = K_TID_NONE;

        /* Still READY: normal return or k_yield() -> back of the queue.
         * BLOCKED / K_EXITED threads are not re-queued. */
        if (k_threads[tid].state == K_READY) {
            ready_push(tid);
        }
        executed++;
    }
    return executed;
}

void k_yield(void) {
    /*
     * The running tid is already off the ready queue during its step; k_run()
     * appends every still-READY caller to the back when the function returns,
     * which is exactly the yield semantics, so there is nothing to do here.
     */
}

void k_exit(void) {
    int tid = cur_tid;
    int i;

    if (tid == K_TID_NONE) {
        return;
    }

    /* Release every lock held by the exiting thread, with normal handoff. */
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (k_locks[i].used && k_locks[i].owner == tid) {
            lock_handoff(i);
        }
    }

    /* A cond-woken waiter is READY while parked on a lock queue; if it exits
     * instead of completing its wait, drop its stale queue entry. */
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (k_locks[i].used) {
            q_remove(k_locks[i].q, &k_locks[i].qn, tid);
        }
    }

    /* Wake every joiner; ascending tid gives the lower-tid tie break. */
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (k_threads[i].state == K_BLOCKED &&
            k_threads[i].block == KB_JOIN &&
            k_threads[i].block_join == tid) {
            k_threads[i].block      = KB_NONE;
            k_threads[i].block_join = K_TID_NONE;
            k_threads[i].state      = K_READY;
            ready_push(i);
        }
    }

    k_threads[tid].state = K_EXITED;
}

int k_join(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS ||
        k_threads[tid].state == K_UNUSED) {
        return -K_EINVAL;
    }
    if (tid == cur_tid) {
        return -K_EINVAL;
    }
    /* A join on an already-exited thread completes immediately, even when
     * invoked from outside a scheduling step. */
    if (k_threads[tid].state == K_EXITED) {
        return 0;
    }
    /* Live target but no caller thread to block: nothing valid can be done. */
    if (cur_tid == K_TID_NONE) {
        return -K_EINVAL;
    }

    k_threads[cur_tid].block      = KB_JOIN;
    k_threads[cur_tid].block_join = tid;
    k_threads[cur_tid].state      = K_BLOCKED;
    return K_PENDING;
}

/* ---- locks -------------------------------------------------------------- */

int k_lock_create(void) {
    int h;

    for (h = 0; h < K_MAX_LOCKS; h++) {
        if (!k_locks[h].used) {
            k_locks[h].used  = 1;
            k_locks[h].owner = K_TID_NONE;
            k_locks[h].qn    = 0;
            return h;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    if (cur_tid == K_TID_NONE || !lock_valid(lock)) {
        return -K_EINVAL;
    }

    klock_t *lk = &k_locks[lock];

    /* Ownership already held: either a recursive-style call or the retry of
     * the acquire that blocked before ownership was handed to us. */
    if (lk->owner == cur_tid) {
        return 0;
    }

    if (lk->owner == K_TID_NONE) {
        lk->owner = cur_tid;
        return 0;
    }

    if (!q_contains(lk->q, lk->qn, cur_tid)) {
        q_push_back(lk->q, &lk->qn, cur_tid);
    }
    k_threads[cur_tid].block      = KB_LOCK;
    k_threads[cur_tid].block_lock = lock;
    k_threads[cur_tid].state      = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (k_locks[lock].owner != cur_tid) {
        return -K_EPERM;
    }
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (k_locks[lock].owner != K_TID_NONE || k_locks[lock].qn != 0) {
        return -K_EBUSY;
    }
    k_locks[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_valid(lock)) {
        return K_TID_NONE;
    }
    return k_locks[lock].owner;
}

/* ---- condition variables ------------------------------------------------ */

int k_cond_create(void) {
    int h;

    for (h = 0; h < K_MAX_CONDS; h++) {
        if (!k_conds[h].used) {
            k_conds[h].used = 1;
            k_conds[h].qn   = 0;
            return h;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    if (cur_tid == K_TID_NONE || !cond_valid(cond) || !lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (k_locks[lock].owner != cur_tid) {
        return -K_EINVAL;
    }

    kthread_t *self = &k_threads[cur_tid];

    /* Retry after a signal moved us onto the lock queue. */
    if (self->block == KB_COND_LOCK) {
        if (k_locks[lock].owner == cur_tid) {
            self->block      = KB_NONE;
            self->block_cond = K_HANDLE_NONE;
            self->block_lock = K_HANDLE_NONE;
            return 0;
        }
        /* Lock not yet released to us; stay parked at the lock-queue front. */
        return K_PENDING;
    }

    /* Fresh wait: release the lock (with handoff), then block on the cond. */
    lock_handoff(lock);

    self->block      = KB_COND;
    self->block_cond = cond;
    self->block_lock = lock;
    self->state      = K_BLOCKED;
    q_push_back(k_conds[cond].q, &k_conds[cond].qn, cur_tid);
    return K_PENDING;
}

int k_cond_signal(int cond) {
    int tid;

    if (!cond_valid(cond) || k_conds[cond].qn == 0) {
        return 0;
    }

    tid = q_pop_front(k_conds[cond].q, &k_conds[cond].qn);
    wake_cond_waiter(tid);
    return 0;
}

int k_cond_broadcast(int cond) {
    kcond_t *cv;
    int i;

    if (!cond_valid(cond)) {
        return 0;
    }
    cv = &k_conds[cond];

    /*
     * FIFO pass: mark every waiter woken and append it to the ready queue in
     * waiting order. For an unowned lock the longest waiter takes ownership
     * immediately; the rest are queued in the reverse pass below.
     */
    for (i = 0; i < cv->qn; i++) {
        int tid  = cv->q[i];
        int lock = k_threads[tid].block_lock;

        k_threads[tid].block = KB_COND_LOCK;
        k_threads[tid].state = K_READY;
        ready_push(tid);

        if (k_locks[lock].owner == K_TID_NONE) {
            k_locks[lock].owner = tid;
        }
    }

    /*
     * Reverse pass with push_front keeps FIFO order per lock; the waiter that
     * was granted ownership above is not queued. Waiters may name different
     * locks.
     */
    for (i = cv->qn - 1; i >= 0; i--) {
        int tid  = cv->q[i];
        int lock = k_threads[tid].block_lock;
        if (k_locks[lock].owner != tid) {
            q_push_front(k_locks[lock].q, &k_locks[lock].qn, tid);
        }
    }

    cv->qn = 0;
    return 0;
}

int k_cond_destroy(int cond) {
    if (!cond_valid(cond)) {
        return -K_EINVAL;
    }
    if (k_conds[cond].qn != 0) {
        return -K_EBUSY;
    }
    k_conds[cond].used = 0;
    return 0;
}
