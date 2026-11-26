#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * All state lives in fixed-size static tables; there is no real concurrency:
 * the caller drives the system one scheduling step at a time through k_run().
 * One step invokes one READY thread's function once. A blocking call that
 * cannot complete yet blocks the caller and returns K_PENDING; the thread
 * function must return immediately, and when the kernel invokes the thread
 * again the same call is retried (and then either completes or blocks again).
 */

/* What blocking call a thread is retrying, if any. */
enum {
    P_NONE = 0,   /* no pending call */
    P_ACQUIRE,    /* k_lock_acquire(p_lock) pending; queued on that lock */
    P_COND,       /* k_cond_wait(p_cond, p_lock) pending; on the cond queue */
    P_COND_LOCK,  /* cond wait was signalled; queued on p_lock to re-own it */
    P_JOIN,       /* k_join(p_join) pending */
    P_JOIN_DONE   /* the join target exited while we waited; retry returns 0 */
};

typedef struct {
    int buf[K_MAX_THREADS];
    int head;
    int count;
} waitq_t;

typedef struct {
    k_thread_fn   fn;
    void         *arg;
    int           state;   /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    unsigned long seq;     /* READY-queue age: smaller seq = READY longer */
    int           pending; /* P_* */
    int           p_lock;
    int           p_cond;
    int           p_join;
    waitq_t       joiners; /* tids blocked in k_join(this tid), in join order */
} thread_t;

typedef struct {
    int     in_use;
    int     owner;   /* tid, or K_TID_NONE */
    waitq_t wq;      /* FIFO of tids waiting to acquire */
} lock_t;

typedef struct {
    int     in_use;
    waitq_t wq;      /* FIFO of tids waiting on the condition */
} cond_t;

static thread_t threads[K_MAX_THREADS];
static lock_t   locks[K_MAX_LOCKS];
static cond_t   conds[K_MAX_CONDS];

static int           running_tid = K_TID_NONE;
static unsigned long seq_counter;

/* --- waiter-queue helpers (tiny ring buffers) --- */

static void q_push_back(waitq_t *q, int tid) {
    q->buf[(q->head + q->count) % K_MAX_THREADS] = tid;
    q->count++;
}

static void q_push_front(waitq_t *q, int tid) {
    q->head = (q->head + K_MAX_THREADS - 1) % K_MAX_THREADS;
    q->buf[q->head] = tid;
    q->count++;
}

static int q_pop(waitq_t *q) {
    int tid = q->buf[q->head];
    q->head = (q->head + 1) % K_MAX_THREADS;
    q->count--;
    return tid;
}

static int q_contains(const waitq_t *q, int tid) {
    for (int i = 0; i < q->count; i++)
        if (q->buf[(q->head + i) % K_MAX_THREADS] == tid)
            return 1;
    return 0;
}

static void q_remove(waitq_t *q, int tid) {
    int tmp[K_MAX_THREADS];
    int n = 0;
    for (int i = 0; i < q->count; i++) {
        int t = q->buf[(q->head + i) % K_MAX_THREADS];
        if (t != tid)
            tmp[n++] = t;
    }
    q->head = 0;
    q->count = n;
    for (int i = 0; i < n; i++)
        q->buf[i] = tmp[i];
}

/* Insert `n` tids at the front of `q`, keeping the given order. */
static void q_prepend(waitq_t *q, const int *tids, int n) {
    int tmp[K_MAX_THREADS];
    int m = 0;
    for (int i = 0; i < n && m < K_MAX_THREADS; i++)
        tmp[m++] = tids[i];
    for (int i = 0; i < q->count && m < K_MAX_THREADS; i++)
        tmp[m++] = q->buf[(q->head + i) % K_MAX_THREADS];
    q->head = 0;
    q->count = m;
    for (int i = 0; i < m; i++)
        q->buf[i] = tmp[i];
}

/* --- scheduling helpers --- */

/* An unblocked thread becomes READY and goes to the back of the READY queue. */
static void wake(int tid) {
    if (threads[tid].state == K_BLOCKED) {
        threads[tid].state = K_READY;
        threads[tid].seq = ++seq_counter;
    }
}

/* Hand ownership of `lock` (whose owner was just cleared) to the head of its
 * waiter queue, if any. The woken thread cannot be overtaken by a thread that
 * is merely READY: ownership is handed over directly. */
static void handoff(int lock) {
    lock_t *L = &locks[lock];
    while (L->wq.count > 0) {
        int w = q_pop(&L->wq);
        if (threads[w].state == K_UNUSED || threads[w].state == K_EXITED)
            continue; /* defensive: stale queue entry */
        L->owner = w;
        wake(w);
        return;
    }
    L->owner = K_TID_NONE;
}

/* Oldest READY thread (smallest seq); ties broken by the lower thread id,
 * which the ascending scan order provides. */
static int pick_next(void) {
    int best = K_TID_NONE;
    unsigned long best_seq = 0;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state != K_READY)
            continue;
        if (best == K_TID_NONE || threads[i].seq < best_seq) {
            best = i;
            best_seq = threads[i].seq;
        }
    }
    return best;
}

/* Clear a thread slot (also used when an exited slot is reused by k_spawn). */
static void thread_slot_reset(int i) {
    threads[i].fn = NULL;
    threads[i].arg = NULL;
    threads[i].state = K_UNUSED;
    threads[i].seq = 0;
    threads[i].pending = P_NONE;
    threads[i].p_lock = K_HANDLE_NONE;
    threads[i].p_cond = K_HANDLE_NONE;
    threads[i].p_join = K_TID_NONE;
    threads[i].joiners.head = 0;
    threads[i].joiners.count = 0;
}

/* --- thread API --- */

void k_init(void) {
    running_tid = K_TID_NONE;
    seq_counter = 0;
    for (int i = 0; i < K_MAX_THREADS; i++)
        thread_slot_reset(i);
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].in_use = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].wq.head = 0;
        locks[i].wq.count = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        conds[i].in_use = 0;
        conds[i].wq.head = 0;
        conds[i].wq.count = 0;
    }
}

int k_spawn(k_thread_fn fn, void *arg) {
    if (fn == NULL)
        return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            thread_slot_reset(i);
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].state = K_READY;
            threads[i].seq = ++seq_counter;
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return threads[tid].state;
}

int k_current(void) {
    return running_tid;
}

int k_run(int max_steps) {
    if (max_steps < 0)
        return -1;
    int steps = 0;
    while (steps < max_steps) {
        int tid = pick_next();
        if (tid == K_TID_NONE)
            break;
        k_thread_fn fn = threads[tid].fn;
        void *arg = threads[tid].arg;
        running_tid = tid;
        fn(arg);
        running_tid = K_TID_NONE;
        steps++;
        /* Returning from the function (or k_yield) puts the thread at the
         * back of the READY queue. */
        if (threads[tid].state == K_READY)
            threads[tid].seq = ++seq_counter;
    }
    return steps;
}

void k_yield(void) {
    int tid = running_tid;
    if (tid == K_TID_NONE)
        return;
    threads[tid].seq = ++seq_counter; /* back of the READY queue */
}

void k_exit(void) {
    int tid = running_tid;
    if (tid == K_TID_NONE)
        return; /* outside a step: no effect */
    threads[tid].state = K_EXITED;
    threads[tid].pending = P_NONE;
    /* Defensive: an exiting thread cannot stay queued anywhere. */
    for (int i = 0; i < K_MAX_LOCKS; i++)
        q_remove(&locks[i].wq, tid);
    for (int i = 0; i < K_MAX_CONDS; i++)
        q_remove(&conds[i].wq, tid);
    /* Wake every thread blocked in k_join(tid), in the order they joined. */
    waitq_t *J = &threads[tid].joiners;
    while (J->count > 0) {
        int w = q_pop(J);
        if (threads[w].state == K_BLOCKED &&
            threads[w].pending == P_JOIN && threads[w].p_join == tid) {
            threads[w].pending = P_JOIN_DONE;
            threads[w].state = K_READY;
            threads[w].seq = ++seq_counter;
        }
        /* stale entry: the thread is no longer waiting for this join */
    }
    /* Defensive: this thread cannot itself be waiting in a join queue. */
    for (int i = 0; i < K_MAX_THREADS; i++)
        if (i != tid)
            q_remove(&threads[i].joiners, tid);
}

int k_join(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS || threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    int self = running_tid;
    if (self == K_TID_NONE)
        return -K_EINVAL; /* joins need a step context */
    if (tid == self)
        return -K_EINVAL;
    thread_t *t = &threads[self];
    if (t->pending == P_JOIN_DONE && t->p_join == tid) {
        t->pending = P_NONE; /* the target already exited: complete the join */
        return 0;
    }
    if (threads[tid].state == K_EXITED) {
        t->pending = P_NONE;
        return 0; /* already exited: completes immediately */
    }
    if (q_contains(&threads[tid].joiners, self)) {
        t->state = K_BLOCKED;
        t->pending = P_JOIN;
        return K_PENDING; /* already waiting: never enqueue twice */
    }
    t->state = K_BLOCKED;
    t->pending = P_JOIN;
    t->p_join = tid;
    q_push_back(&threads[tid].joiners, self);
    return K_PENDING;
}

/* --- lock API --- */

int k_lock_create(void) {
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].in_use) {
            locks[i].in_use = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].wq.head = 0;
            locks[i].wq.count = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].in_use)
        return -K_EINVAL;
    int tid = running_tid;
    if (tid == K_TID_NONE)
        return -K_EINVAL; /* blocking calls need a step context */
    lock_t *L = &locks[lock];
    thread_t *t = &threads[tid];
    if (L->owner == tid) {
        /* Retry after a handoff: the lock is already ours. */
        if (t->pending == P_ACQUIRE)
            t->pending = P_NONE;
        return 0;
    }
    if (L->owner == K_TID_NONE) {
        L->owner = tid;
        if (t->pending == P_ACQUIRE)
            t->pending = P_NONE;
        return 0;
    }
    /* Held by another thread: join the FIFO queue (never twice). */
    if (q_contains(&L->wq, tid)) {
        t->state = K_BLOCKED;
        t->pending = P_ACQUIRE;
        return K_PENDING;
    }
    q_push_back(&L->wq, tid);
    t->state = K_BLOCKED;
    t->pending = P_ACQUIRE;
    t->p_lock = lock;
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].in_use)
        return -K_EINVAL;
    int tid = running_tid;
    if (tid == K_TID_NONE)
        return -K_EINVAL; /* blocking calls need a step context */
    lock_t *L = &locks[lock];
    if (L->owner != tid)
        return -K_EPERM; /* not the owner: state unchanged */
    L->owner = K_TID_NONE;
    handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].in_use)
        return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].wq.count > 0)
        return -K_EBUSY;
    locks[lock].in_use = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].in_use)
        return K_TID_NONE;
    return locks[lock].owner;
}

/* --- condition-variable API --- */

int k_cond_create(void) {
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].in_use) {
            conds[i].in_use = 1;
            conds[i].wq.head = 0;
            conds[i].wq.count = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

/* Move a signalled condition waiter to the front of its lock's wait queue.
 * If the lock is free it takes ownership immediately and becomes READY;
 * otherwise it stays BLOCKED until the owner releases (handoff hands it the
 * lock then). */
static void cond_signal_waiter(int w) {
    thread_t *t = &threads[w];
    int lock = t->p_lock;
    t->pending = P_COND_LOCK;
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].in_use) {
        /* The lock disappeared while the waiter waited: wake it so its retry
         * can report the invalid handle instead of hanging forever. */
        t->pending = P_NONE;
        wake(w);
        return;
    }
    q_push_front(&locks[lock].wq, w);
    if (locks[lock].owner == K_TID_NONE)
        handoff(lock); /* free lock: the (new) head takes it and turns READY */
}

int k_cond_wait(int cond, int lock) {
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].in_use)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].in_use)
        return -K_EINVAL;
    int tid = running_tid;
    if (tid == K_TID_NONE)
        return -K_EINVAL; /* blocking calls need a step context */
    thread_t *t = &threads[tid];
    lock_t *L = &locks[lock];
    if (t->pending == P_COND_LOCK && t->p_cond == cond && t->p_lock == lock) {
        if (L->owner == tid) {
            t->pending = P_NONE; /* the wait completed: lock owned again */
            return 0;
        }
        /* Signalled, but the lock has not reached us yet: block again. */
        t->state = K_BLOCKED;
        return K_PENDING;
    }
    if (L->owner != tid)
        return -K_EINVAL; /* must hold the lock */
    /* Join the condition's FIFO queue first, then release the lock (handing
     * it to the lock's longest-waiting waiter, if any). */
    if (!q_contains(&conds[cond].wq, tid))
        q_push_back(&conds[cond].wq, tid);
    t->state = K_BLOCKED;
    t->pending = P_COND;
    t->p_cond = cond;
    t->p_lock = lock;
    L->owner = K_TID_NONE;
    handoff(lock);
    return K_PENDING;
}

int k_cond_signal(int cond) {
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].in_use)
        return -K_EINVAL;
    cond_t *C = &conds[cond];
    if (C->wq.count == 0)
        return 0; /* no waiter: nothing to do, not remembered */
    int w = q_pop(&C->wq); /* longest-waiting waiter */
    cond_signal_waiter(w);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].in_use)
        return -K_EINVAL;
    cond_t *C = &conds[cond];
    int n = C->wq.count;
    if (n == 0)
        return 0;
    int moved[K_MAX_THREADS];
    int valid[K_MAX_THREADS];
    for (int i = 0; i < n; i++)
        moved[i] = q_pop(&C->wq); /* FIFO order */
    for (int i = 0; i < n; i++) {
        int w = moved[i];
        int lock = threads[w].p_lock;
        if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].in_use) {
            /* The lock disappeared while the waiter waited: wake it so its
             * retry can report the invalid handle instead of hanging. */
            threads[w].pending = P_NONE;
            valid[i] = 0;
            wake(w);
        } else {
            threads[w].pending = P_COND_LOCK;
            valid[i] = 1;
        }
    }

    /* Move every waiter to the front of its lock's queue, preserving the
     * order in which the waiters were moved. Normally all of them reference
     * the same lock; several locks are handled defensively. */
    int done[K_MAX_LOCKS];
    for (int i = 0; i < K_MAX_LOCKS; i++)
        done[i] = 0;
    for (int i = 0; i < n; i++) {
        if (!valid[i])
            continue;
        int lock = threads[moved[i]].p_lock;
        if (done[lock])
            continue;
        done[lock] = 1;
        int group[K_MAX_THREADS];
        int gn = 0;
        for (int j = 0; j < n; j++) {
            if (valid[j] && threads[moved[j]].p_lock == lock)
                group[gn++] = moved[j];
        }
        q_prepend(&locks[lock].wq, group, gn);
        if (locks[lock].owner == K_TID_NONE)
            handoff(lock); /* only the head acquires; the rest stay BLOCKED */
    }
    return 0;
}

int k_cond_destroy(int cond) {
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].in_use)
        return -K_EINVAL;
    if (conds[cond].wq.count > 0)
        return -K_EBUSY;
    conds[cond].in_use = 0;
    return 0;
}
