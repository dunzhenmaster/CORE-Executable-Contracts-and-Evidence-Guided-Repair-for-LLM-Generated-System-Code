#include "kernel.h"

/*
 * Deterministic cooperative kernel. All bookkeeping lives in the fixed-size
 * static tables below: no allocator, no threads, no signals, no atomics.
 */

enum {
    BLK_NONE = 0,
    BLK_LOCK = 1,
    BLK_COND = 2,
    BLK_JOIN = 3
};

typedef struct {
    int          state;     /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn  fn;
    void        *arg;
    int          blk;       /* BLK_* reason while blocked/queued          */
    int          blk_id;    /* lock handle, cond handle, or join target   */
    int          wait_lock; /* lock held when entering a cond wait        */
} thread_t;

typedef struct {
    int used;
    int owner;                              /* K_TID_NONE when free */
    int waiters[K_MAX_THREADS];             /* FIFO queue of tids   */
    int wait_count;
} lock_t;

typedef struct {
    int used;
    int waiters[K_MAX_THREADS];             /* FIFO queue of tids   */
    int wait_count;
} cond_t;

static thread_t threads[K_MAX_THREADS];
static lock_t   locks[K_MAX_LOCKS];
static cond_t   conds[K_MAX_CONDS];

/* READY queue, oldest-ready first. Enqueue order is deterministic, so FIFO
 * age ordering is automatic; operations that wake several threads at once
 * enqueue them in FIFO (and, for scans, ascending tid) order. */
static int ready_q[K_MAX_THREADS];
static int ready_count;

static int current_tid;

/* ---------------- ready queue helpers ---------------- */

static void ready_push(int tid) {
    int i;
    for (i = 0; i < ready_count; i++) {
        if (ready_q[i] == tid) return;      /* never duplicate an entry */
    }
    ready_q[ready_count++] = tid;
}

static int ready_pop(void) {
    int tid = ready_q[0];
    int i;
    for (i = 1; i < ready_count; i++) {
        ready_q[i - 1] = ready_q[i];
    }
    ready_count--;
    return tid;
}

static void ready_remove(int tid) {
    int i, j;
    for (i = 0; i < ready_count; i++) {
        if (ready_q[i] == tid) {
            for (j = i + 1; j < ready_count; j++) {
                ready_q[j - 1] = ready_q[j];
            }
            ready_count--;
            return;
        }
    }
}

/* ---------------- lock/cond queue helpers ---------------- */

static int lock_has_waiter(int lk, int tid) {
    int i;
    for (i = 0; i < locks[lk].wait_count; i++) {
        if (locks[lk].waiters[i] == tid) return 1;
    }
    return 0;
}

static void lock_queue_remove(int lk, int tid) {
    int i, j;
    for (i = 0; i < locks[lk].wait_count; i++) {
        if (locks[lk].waiters[i] == tid) {
            for (j = i + 1; j < locks[lk].wait_count; j++) {
                locks[lk].waiters[j - 1] = locks[lk].waiters[j];
            }
            locks[lk].wait_count--;
            return;
        }
    }
}

static void lock_queue_push_front(int lk, int tid) {
    int i;
    for (i = locks[lk].wait_count; i > 0; i--) {
        locks[lk].waiters[i] = locks[lk].waiters[i - 1];
    }
    locks[lk].waiters[0] = tid;
    locks[lk].wait_count++;
}

static void cond_queue_remove(int cd, int tid) {
    int i, j;
    for (i = 0; i < conds[cd].wait_count; i++) {
        if (conds[cd].waiters[i] == tid) {
            for (j = i + 1; j < conds[cd].wait_count; j++) {
                conds[cd].waiters[j - 1] = conds[cd].waiters[j];
            }
            conds[cd].wait_count--;
            return;
        }
    }
}

/* Hand the lock to its longest-waiting queued thread, if any. */
static void lock_handoff(int lk) {
    locks[lk].owner = K_TID_NONE;
    if (locks[lk].wait_count > 0) {
        int w = locks[lk].waiters[0];
        int i;
        for (i = 1; i < locks[lk].wait_count; i++) {
            locks[lk].waiters[i - 1] = locks[lk].waiters[i];
        }
        locks[lk].wait_count--;
        locks[lk].owner = w;
        /* A normal waiter is BLOCKED; a signalled cond waiter may already
         * be READY (it stays in this queue until it receives the lock). */
        if (threads[w].state == K_BLOCKED) {
            threads[w].state = K_READY;
            threads[w].blk   = BLK_NONE;
            ready_push(w);
        }
    }
}

/* ---------------- lifecycle ---------------- */

void k_init(void) {
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        threads[i].state     = K_UNUSED;
        threads[i].fn        = 0;
        threads[i].arg       = 0;
        threads[i].blk       = BLK_NONE;
        threads[i].blk_id    = K_HANDLE_NONE;
        threads[i].wait_lock = K_HANDLE_NONE;
        ready_q[i] = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        int j;
        locks[i].used       = 0;
        locks[i].owner      = K_TID_NONE;
        locks[i].wait_count = 0;
        for (j = 0; j < K_MAX_THREADS; j++) locks[i].waiters[j] = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        int j;
        conds[i].used       = 0;
        conds[i].wait_count = 0;
        for (j = 0; j < K_MAX_THREADS; j++) conds[i].waiters[j] = K_TID_NONE;
    }
    ready_count = 0;
    current_tid = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int tid;
    if (fn == 0) return K_TID_NONE;
    for (tid = 0; tid < K_MAX_THREADS; tid++) {
        if (threads[tid].state == K_UNUSED) break;
    }
    if (tid == K_MAX_THREADS) return K_TID_NONE;

    threads[tid].state     = K_READY;
    threads[tid].fn        = fn;
    threads[tid].arg       = arg;
    threads[tid].blk       = BLK_NONE;
    threads[tid].blk_id    = K_HANDLE_NONE;
    threads[tid].wait_lock = K_HANDLE_NONE;
    ready_push(tid);
    return tid;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return threads[tid].state;
}

int k_current(void) {
    return current_tid;
}

int k_run(int max_steps) {
    int executed = 0;
    if (max_steps < 0) return -1;

    while (executed < max_steps && ready_count > 0) {
        int tid = ready_pop();
        if (threads[tid].state != K_READY) continue;

        current_tid = tid;
        threads[tid].fn(threads[tid].arg);
        current_tid = K_TID_NONE;

        /* A thread that simply returns (or called k_yield) stays READY and
         * goes to the back of the queue. Blocked/exited threads stay out. */
        if (threads[tid].state == K_READY) {
            ready_push(tid);
        }
        executed++;
    }
    return executed;
}

void k_yield(void) {
    /* Moving the caller to the back of the READY queue is done uniformly by
     * k_run() once the step returns; nothing else to do here. */
}

void k_exit(void) {
    int tid = current_tid;
    int i;
    if (tid == K_TID_NONE) return;

    /* Release every lock this thread owns, handing each to its head waiter. */
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (locks[i].used && locks[i].owner == tid) {
            lock_handoff(i);
        }
    }
    /* Drop out of any queues it may still sit in (e.g. a signalled cond
     * waiter that is READY but queued on a lock). */
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (locks[i].used) lock_queue_remove(i, tid);
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (conds[i].used) cond_queue_remove(i, tid);
    }
    /* Wake every thread blocked joining this one. Scanned by ascending tid,
     * which also settles same-instant age ties by lower tid. */
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_BLOCKED &&
            threads[i].blk == BLK_JOIN &&
            threads[i].blk_id == tid) {
            threads[i].state  = K_READY;
            threads[i].blk    = BLK_NONE;
            threads[i].blk_id = K_HANDLE_NONE;
            ready_push(i);
        }
    }

    threads[tid].state     = K_EXITED;
    threads[tid].fn        = 0;
    threads[tid].arg       = 0;
    threads[tid].blk       = BLK_NONE;
    threads[tid].blk_id    = K_HANDLE_NONE;
    threads[tid].wait_lock = K_HANDLE_NONE;
    ready_remove(tid);
}

int k_join(int target) {
    int tid = current_tid;
    if (target < 0 || target >= K_MAX_THREADS ||
        threads[target].state == K_UNUSED) {
        return -K_EINVAL;
    }
    if (tid == target) return -K_EINVAL;
    if (threads[target].state == K_EXITED) return 0;

    threads[tid].state  = K_BLOCKED;
    threads[tid].blk    = BLK_JOIN;
    threads[tid].blk_id = target;
    return K_PENDING;
}

/* ---------------- locks ---------------- */

int k_lock_create(void) {
    int h;
    for (h = 0; h < K_MAX_LOCKS; h++) {
        if (!locks[h].used) {
            int j;
            locks[h].used       = 1;
            locks[h].owner      = K_TID_NONE;
            locks[h].wait_count = 0;
            for (j = 0; j < K_MAX_THREADS; j++) {
                locks[h].waiters[j] = K_TID_NONE;
            }
            return h;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lk) {
    int tid = current_tid;
    if (lk < 0 || lk >= K_MAX_LOCKS || !locks[lk].used) return -K_EINVAL;

    if (locks[lk].owner == tid) return 0;       /* already owns it */

    if (locks[lk].owner == K_TID_NONE) {
        locks[lk].owner = tid;
        threads[tid].blk = BLK_NONE;
        return 0;
    }

    /* Held: queue (a retried call must not enqueue the tid twice). */
    if (!lock_has_waiter(lk, tid)) {
        locks[lk].waiters[locks[lk].wait_count++] = tid;
    }
    threads[tid].state  = K_BLOCKED;
    threads[tid].blk    = BLK_LOCK;
    threads[tid].blk_id = lk;
    return K_PENDING;
}

int k_lock_release(int lk) {
    int tid = current_tid;
    if (lk < 0 || lk >= K_MAX_LOCKS || !locks[lk].used) return -K_EINVAL;
    if (locks[lk].owner != tid) return -K_EPERM;

    lock_handoff(lk);
    return 0;
}

int k_lock_destroy(int lk) {
    if (lk < 0 || lk >= K_MAX_LOCKS || !locks[lk].used) return -K_EINVAL;
    if (locks[lk].owner != K_TID_NONE || locks[lk].wait_count > 0) {
        return -K_EBUSY;
    }
    locks[lk].used = 0;
    return 0;
}

int k_lock_owner(int lk) {
    if (lk < 0 || lk >= K_MAX_LOCKS || !locks[lk].used) return K_TID_NONE;
    return locks[lk].owner;
}

/* ---------------- condition variables ---------------- */

int k_cond_create(void) {
    int h;
    for (h = 0; h < K_MAX_CONDS; h++) {
        if (!conds[h].used) {
            int j;
            conds[h].used       = 1;
            conds[h].wait_count = 0;
            for (j = 0; j < K_MAX_THREADS; j++) {
                conds[h].waiters[j] = K_TID_NONE;
            }
            return h;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cd, int lk) {
    int tid = current_tid;
    if (cd < 0 || cd >= K_MAX_CONDS || !conds[cd].used) return -K_EINVAL;
    if (lk < 0 || lk >= K_MAX_LOCKS || !locks[lk].used) return -K_EINVAL;

    /* Retry after a signal: the waiter has been moved onto the lock queue and
     * is READY; the wait completes once it actually holds the lock again. */
    if (threads[tid].blk == BLK_LOCK && threads[tid].blk_id == lk) {
        if (locks[lk].owner == tid) {
            threads[tid].blk       = BLK_NONE;
            threads[tid].blk_id    = K_HANDLE_NONE;
            threads[tid].wait_lock = K_HANDLE_NONE;
            return 0;
        }
        return K_PENDING;
    }

    /* First entry: the caller must own the lock. */
    if (locks[lk].owner != tid) return -K_EINVAL;

    /* Release the lock (with direct handoff to its head waiter) and block on
     * the condition, remembering which lock to requeue onto when signalled. */
    lock_handoff(lk);

    conds[cd].waiters[conds[cd].wait_count++] = tid;
    threads[tid].state     = K_BLOCKED;
    threads[tid].blk       = BLK_COND;
    threads[tid].blk_id    = cd;
    threads[tid].wait_lock = lk;
    return K_PENDING;
}

int k_cond_signal(int cd) {
    int t, lk;
    if (cd < 0 || cd >= K_MAX_CONDS || !conds[cd].used) return 0;
    if (conds[cd].wait_count == 0) return 0;

    /* Longest-waiting waiter first. */
    t = conds[cd].waiters[0];
    {
        int i;
        for (i = 1; i < conds[cd].wait_count; i++) {
            conds[cd].waiters[i - 1] = conds[cd].waiters[i];
        }
        conds[cd].wait_count--;
    }

    lk = threads[t].wait_lock;
    /* To the FRONT of the lock's queue, ahead of every ordinary waiter. */
    lock_queue_push_front(lk, t);

    threads[t].state  = K_READY;
    threads[t].blk    = BLK_LOCK;
    threads[t].blk_id = lk;
    ready_push(t);
    return 0;
}

int k_cond_broadcast(int cd) {
    int tmp[K_MAX_THREADS];
    int n, i;
    if (cd < 0 || cd >= K_MAX_CONDS || !conds[cd].used) return 0;

    n = conds[cd].wait_count;
    for (i = 0; i < n; i++) tmp[i] = conds[cd].waiters[i];
    conds[cd].wait_count = 0;

    /* Move every waiter, in FIFO order, to the front of its lock's queue.
     * Waiters sharing one lock keep their relative FIFO order at the front. */
    for (i = 0; i < n; i++) {
        int t  = tmp[i];
        int lk = threads[t].wait_lock;
        int pos = 0, k;
        /* Insert after the batch entries for this lock already placed. */
        for (k = 0; k < i; k++) {
            if (threads[tmp[k]].wait_lock == lk) pos++;
        }
        for (k = locks[lk].wait_count; k > pos; k--) {
            locks[lk].waiters[k] = locks[lk].waiters[k - 1];
        }
        locks[lk].waiters[pos] = t;
        locks[lk].wait_count++;

        threads[t].state  = K_READY;
        threads[t].blk    = BLK_LOCK;
        threads[t].blk_id = lk;
        ready_push(t);
    }
    return 0;
}

int k_cond_destroy(int cd) {
    if (cd < 0 || cd >= K_MAX_CONDS || !conds[cd].used) return -K_EINVAL;
    if (conds[cd].wait_count > 0) return -K_EBUSY;
    conds[cd].used = 0;
    return 0;
}
