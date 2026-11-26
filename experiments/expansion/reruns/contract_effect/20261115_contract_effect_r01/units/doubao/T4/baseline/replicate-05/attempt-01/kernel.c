#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * All state lives in fixed-size static tables. There is no real concurrency:
 * k_run() picks one READY thread per step and invokes its function once.
 * Blocking operations record what the caller is waiting for, mark the thread
 * BLOCKED and return K_PENDING; the thread function is re-invoked later and
 * retries the call, which then completes (returning 0) or blocks again.
 */

/* Per-thread wait descriptors. */
#define WT_NONE       0
#define WT_LOCK       1  /* queued on wait_lock */
#define WT_COND       2  /* queued on wait_cond, holding no lock */
#define WT_COND_LOCK  3  /* signalled, waiting to re-acquire wait_lock */
#define WT_JOIN       4  /* waiting for wait_tid to exit */

typedef struct {
    int        state;       /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void      *arg;
    int        wait_type;
    int        wait_lock;
    int        wait_cond;
    int        wait_tid;
    long       age;         /* READY-queue age stamp; smaller runs first */
} k_thread_t;

typedef struct {
    int used;
    int owner;                       /* tid, or K_TID_NONE */
    int q[K_MAX_THREADS];            /* FIFO waiter queue, front at index 0 */
    int n;
} k_lock_obj_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];            /* FIFO waiter queue, front at index 0 */
    int n;
} k_cond_obj_t;

static k_thread_t  threads[K_MAX_THREADS];
static k_lock_obj_t locks[K_MAX_LOCKS];
static k_cond_obj_t conds[K_MAX_CONDS];
static int  current_tid;
static long ready_seq;

/* ------------------------------------------------------------------ */
/* Small queue helpers                                                */
/* ------------------------------------------------------------------ */

static int in_queue(const int *q, int n, int tid) {
    int i;
    for (i = 0; i < n; i++) {
        if (q[i] == tid) return 1;
    }
    return 0;
}

static void queue_remove(int *q, int *np, int tid) {
    int i, j;
    for (i = 0, j = 0; i < *np; i++) {
        if (q[i] != tid) {
            q[j++] = q[i];
        }
    }
    *np = j;
}

static void queue_push_back(int *q, int *np, int tid) {
    if (!in_queue(q, *np, tid)) {
        q[(*np)++] = tid;
    }
}

/* Insert tid at the front of the queue, preserving the relative order of
 * every element already queued. */
static void queue_push_front(int *q, int *np, int tid) {
    int i;
    if (in_queue(q, *np, tid)) return;
    for (i = *np; i > 0; i--) {
        q[i] = q[i - 1];
    }
    q[0] = tid;
    (*np)++;
}

/* ------------------------------------------------------------------ */
/* Thread state helpers                                               */
/* ------------------------------------------------------------------ */

static int valid_tid(int tid) {
    return tid >= 0 && tid < K_MAX_THREADS &&
           threads[tid].state != K_UNUSED;
}

static int valid_lock(int h) {
    return h >= 0 && h < K_MAX_LOCKS && locks[h].used;
}

static int valid_cond(int h) {
    return h >= 0 && h < K_MAX_CONDS && conds[h].used;
}

static void mark_ready(int tid) {
    threads[tid].state = K_READY;
    threads[tid].age = ++ready_seq;
}

/* Wake every thread blocked in k_join() on `tid`. */
static void wake_joiners(int tid) {
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_BLOCKED &&
            threads[i].wait_type == WT_JOIN &&
            threads[i].wait_tid == tid) {
            threads[i].wait_type = WT_NONE;
            threads[i].wait_tid = K_TID_NONE;
            mark_ready(i);
        }
    }
}

/*
 * Release `lock` on behalf of `owner_tid` and hand ownership directly to the
 * longest-waiting queued thread, if any. Used by k_lock_release() and by the
 * lock release embedded in k_cond_wait().
 */
static void release_lock(int lock, int owner_tid) {
    k_lock_obj_t *l = &locks[lock];
    int tid;

    l->owner = K_TID_NONE;
    (void)owner_tid;

    if (l->n == 0) return;

    tid = l->q[0];
    queue_remove(l->q, &l->n, tid);
    l->owner = tid;

    /* A WT_LOCK waiter finishes its k_lock_acquire(); a WT_COND_LOCK waiter
     * keeps its marker so its retried k_cond_wait() returns 0. */
    if (threads[tid].wait_type == WT_LOCK) {
        threads[tid].wait_type = WT_NONE;
        threads[tid].wait_lock = K_HANDLE_NONE;
    }
    mark_ready(tid);
}

/* Best-effort release of every lock held by `tid` (used on k_exit()). */
static void release_all_locks(int tid) {
    int h;
    for (h = 0; h < K_MAX_LOCKS; h++) {
        if (locks[h].used && locks[h].owner == tid) {
            release_lock(h, tid);
        }
    }
}

/* Move one signalled condition waiter onto its lock's queue (or hand it the
 * lock directly when the lock is free). */
static void signal_one(int tid) {
    k_thread_t *t = &threads[tid];
    int lock = t->wait_lock;
    k_lock_obj_t *l;

    t->wait_type = WT_COND_LOCK;

    if (!valid_lock(lock)) {
        /* Lock vanished out from under the waiter: nothing coherent to wait
         * for, just make the thread runnable. */
        t->wait_type = WT_NONE;
        mark_ready(tid);
        return;
    }

    l = &locks[lock];
    if (l->owner == K_TID_NONE && l->n == 0) {
        l->owner = tid;
        mark_ready(tid);
    } else {
        queue_push_front(l->q, &l->n, tid);
        mark_ready(tid);
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

void k_init(void) {
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        threads[i].state = K_UNUSED;
        threads[i].fn = (k_thread_fn)0;
        threads[i].arg = (void *)0;
        threads[i].wait_type = WT_NONE;
        threads[i].wait_lock = K_HANDLE_NONE;
        threads[i].wait_cond = K_HANDLE_NONE;
        threads[i].wait_tid = K_TID_NONE;
        threads[i].age = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].used = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].n = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        conds[i].used = 0;
        conds[i].n = 0;
    }
    current_tid = K_TID_NONE;
    ready_seq = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int tid;

    if (fn == (k_thread_fn)0) return K_TID_NONE;

    for (tid = 0; tid < K_MAX_THREADS; tid++) {
        if (threads[tid].state == K_UNUSED) break;
    }
    if (tid == K_MAX_THREADS) return K_TID_NONE;

    threads[tid].state = K_READY;
    threads[tid].fn = fn;
    threads[tid].arg = arg;
    threads[tid].wait_type = WT_NONE;
    threads[tid].wait_lock = K_HANDLE_NONE;
    threads[tid].wait_cond = K_HANDLE_NONE;
    threads[tid].wait_tid = K_TID_NONE;
    threads[tid].age = ++ready_seq;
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
    int steps;
    int tid;
    int best;

    if (max_steps < 0) return -1;

    for (steps = 0; steps < max_steps; steps++) {
        /* Longest-waiting READY thread (smallest age stamp); ties go to the
         * lower tid. */
        best = K_TID_NONE;
        for (tid = 0; tid < K_MAX_THREADS; tid++) {
            if (threads[tid].state != K_READY) continue;
            if (best == K_TID_NONE ||
                threads[tid].age < threads[best].age ||
                (threads[tid].age == threads[best].age && tid < best)) {
                best = tid;
            }
        }
        if (best == K_TID_NONE) break;

        current_tid = best;
        threads[best].fn(threads[best].arg);
        current_tid = K_TID_NONE;

        /* A thread that simply returns (or yielded) goes to the back of the
         * READY queue. Blocked/exited threads keep their new state. */
        if (threads[best].state == K_READY) {
            threads[best].age = ++ready_seq;
        }
    }
    return steps;
}

void k_yield(void) {
    if (current_tid == K_TID_NONE) return;
    if (threads[current_tid].state == K_READY) {
        threads[current_tid].age = ++ready_seq;
    }
}

void k_exit(void) {
    int tid;

    if (current_tid == K_TID_NONE) return;
    tid = current_tid;

    /* Detach from anything the thread might be queued on (a running thread
     * normally holds no queue membership, but stay defensive). */
    release_all_locks(tid);
    {
        int h;
        for (h = 0; h < K_MAX_LOCKS; h++) {
            if (locks[h].used) queue_remove(locks[h].q, &locks[h].n, tid);
        }
        for (h = 0; h < K_MAX_CONDS; h++) {
            if (conds[h].used) queue_remove(conds[h].q, &conds[h].n, tid);
        }
    }

    threads[tid].state = K_EXITED;
    threads[tid].wait_type = WT_NONE;
    threads[tid].wait_lock = K_HANDLE_NONE;
    threads[tid].wait_cond = K_HANDLE_NONE;
    threads[tid].wait_tid = K_TID_NONE;

    wake_joiners(tid);
}

int k_join(int tid) {
    if (current_tid == K_TID_NONE) return -K_EINVAL;
    if (!valid_tid(tid) || tid == current_tid) return -K_EINVAL;

    if (threads[tid].state == K_EXITED) return 0;

    threads[current_tid].state = K_BLOCKED;
    threads[current_tid].wait_type = WT_JOIN;
    threads[current_tid].wait_tid = tid;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* Locks                                                              */
/* ------------------------------------------------------------------ */

int k_lock_create(void) {
    int h;
    for (h = 0; h < K_MAX_LOCKS; h++) {
        if (!locks[h].used) {
            locks[h].used = 1;
            locks[h].owner = K_TID_NONE;
            locks[h].n = 0;
            return h;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    k_lock_obj_t *l;

    if (current_tid == K_TID_NONE || !valid_lock(lock)) return -K_EINVAL;
    l = &locks[lock];

    if (l->owner == current_tid) {
        /* Already owned by the caller: acquire completes immediately. */
        return 0;
    }

    if (l->owner == K_TID_NONE) {
        l->owner = current_tid;
        return 0;
    }

    /* Held by another thread: queue FIFO and block. */
    queue_push_back(l->q, &l->n, current_tid);
    threads[current_tid].state = K_BLOCKED;
    threads[current_tid].wait_type = WT_LOCK;
    threads[current_tid].wait_lock = lock;
    return K_PENDING;
}

int k_lock_release(int lock) {
    k_lock_obj_t *l;

    if (current_tid == K_TID_NONE || !valid_lock(lock)) return -K_EINVAL;
    l = &locks[lock];

    if (l->owner != current_tid) return -K_EPERM;

    release_lock(lock, current_tid);
    return 0;
}

int k_lock_destroy(int lock) {
    k_lock_obj_t *l;

    if (!valid_lock(lock)) return -K_EINVAL;
    l = &locks[lock];
    if (l->owner != K_TID_NONE || l->n != 0) return -K_EBUSY;

    l->used = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!valid_lock(lock)) return K_TID_NONE;
    return locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* Condition variables                                                */
/* ------------------------------------------------------------------ */

int k_cond_create(void) {
    int h;
    for (h = 0; h < K_MAX_CONDS; h++) {
        if (!conds[h].used) {
            conds[h].used = 1;
            conds[h].n = 0;
            return h;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    k_thread_t *t;
    k_cond_obj_t *c;

    if (current_tid == K_TID_NONE ||
        !valid_cond(cond) || !valid_lock(lock)) {
        return -K_EINVAL;
    }
    if (locks[lock].owner != current_tid) return -K_EINVAL;

    t = &threads[current_tid];
    c = &conds[cond];

    /* Retry after a signal: the waiter was moved onto the lock queue. Once it
     * owns the lock again the wait completes; otherwise it keeps blocking. */
    if (t->wait_type == WT_COND_LOCK) {
        if (locks[lock].owner == current_tid) {
            t->wait_type = WT_NONE;
            t->wait_lock = K_HANDLE_NONE;
            t->wait_cond = K_HANDLE_NONE;
            return 0;
        }
        t->state = K_BLOCKED;
        return K_PENDING;
    }

    /* Fresh wait: release the lock (handing it to any queued waiter), then
     * block on the condition. */
    release_lock(lock, current_tid);

    t->wait_type = WT_COND;
    t->wait_cond = cond;
    t->wait_lock = lock;
    t->state = K_BLOCKED;
    queue_push_back(c->q, &c->n, current_tid);
    return K_PENDING;
}

int k_cond_signal(int cond) {
    k_cond_obj_t *c;
    int tid;

    if (!valid_cond(cond)) return 0;
    c = &conds[cond];
    if (c->n == 0) return 0;

    /* Longest-waiting waiter is at the front. */
    tid = c->q[0];
    queue_remove(c->q, &c->n, tid);
    signal_one(tid);
    return 0;
}

int k_cond_broadcast(int cond) {
    k_cond_obj_t *c;
    int tid;

    if (!valid_cond(cond)) return 0;
    c = &conds[cond];

    /* Do exactly what k_cond_signal does, for every waiter, in FIFO order:
     * repeatedly take the longest-waiting waiter off the front. */
    while (c->n > 0) {
        tid = c->q[0];
        queue_remove(c->q, &c->n, tid);
        signal_one(tid);
    }
    return 0;
}

int k_cond_destroy(int cond) {
    k_cond_obj_t *c;

    if (!valid_cond(cond)) return -K_EINVAL;
    c = &conds[cond];
    if (c->n != 0) return -K_EBUSY;

    c->used = 0;
    return 0;
}
