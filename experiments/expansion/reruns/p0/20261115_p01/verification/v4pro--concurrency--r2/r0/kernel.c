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
    P_JOIN        /* k_join(p_join) pending */
};

typedef struct {
    k_thread_fn   fn;
    void         *arg;
    int           state;   /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    unsigned long seq;     /* READY-queue age: smaller seq = READY longer */
    int           pending; /* P_* */
    int           p_lock;
    int           p_cond;
    int           p_join;
} thread_t;

typedef struct {
    int buf[K_MAX_THREADS];
    int head;
    int count;
} waitq_t;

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
    if (q->count >= K_MAX_THREADS)
        return; /* cannot happen: a queue never holds more than all threads */
    q->buf[(q->head + q->count) % K_MAX_THREADS] = tid;
    q->count++;
}

static int q_pop(waitq_t *q) {
    int tid = q->buf[q->head];
    q->head = (q->head + 1) % K_MAX_THREADS;
    q->count--;
    return tid;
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

/* Move a just-signalled condition waiter to the front of its lock's queue.
 * It goes ahead of ordinary lock waiters (it must not be overtaken), but
 * behind cond waiters that were already signalled and are still waiting for
 * the lock, so that cond waiters are served in FIFO (waited-longest-first)
 * order no matter how many signals or broadcasts are in flight. */
static void q_push_signalled(waitq_t *q, int tid) {
    int tmp[K_MAX_THREADS + 1];
    int n = 0;
    int pos = 0;
    if (q->count >= K_MAX_THREADS)
        return; /* cannot happen: the waiter is a thread not already queued */
    for (int i = 0; i < q->count; i++)
        tmp[n++] = q->buf[(q->head + i) % K_MAX_THREADS];
    while (pos < n && threads[tmp[pos]].pending == P_COND_LOCK)
        pos++; /* keep signalled cond waiters ahead in their own FIFO order */
    for (int i = n; i > pos; i--)
        tmp[i] = tmp[i - 1];
    tmp[pos] = tid;
    n++;
    q->head = 0;
    q->count = n;
    for (int i = 0; i < n; i++)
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
        break;
    }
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

/* --- thread API --- */

void k_init(void) {
    running_tid = K_TID_NONE;
    seq_counter = 0;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].state = K_UNUSED;
        threads[i].seq = 0;
        threads[i].pending = P_NONE;
        threads[i].p_lock = K_HANDLE_NONE;
        threads[i].p_cond = K_HANDLE_NONE;
        threads[i].p_join = K_TID_NONE;
    }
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
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].state = K_READY;
            threads[i].seq = ++seq_counter;
            threads[i].pending = P_NONE;
            threads[i].p_lock = K_HANDLE_NONE;
            threads[i].p_cond = K_HANDLE_NONE;
            threads[i].p_join = K_TID_NONE;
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
    /* A thread that is gone cannot keep owning a lock: hand each of its
     * locks directly to its longest-waiting waiter, or leave it free. */
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (locks[i].in_use && locks[i].owner == tid) {
            locks[i].owner = K_TID_NONE;
            handoff(i);
        }
    }
    /* Unblock every thread joining us. They all become READY at the same
     * instant, so they share one seq and ties fall to the lower tid. */
    unsigned long s = ++seq_counter;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_BLOCKED &&
            threads[i].pending == P_JOIN && threads[i].p_join == tid) {
            threads[i].state = K_READY;
            threads[i].seq = s;
        }
    }
}

int k_join(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS || threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    int self = running_tid;
    if (tid == self)
        return -K_EINVAL;
    if (threads[tid].state == K_EXITED) {
        if (self != K_TID_NONE)
            threads[self].pending = P_NONE;
        return 0;
    }
    if (self == K_TID_NONE)
        return K_PENDING; /* nobody to block outside a step */
    threads[self].state = K_BLOCKED;
    threads[self].pending = P_JOIN;
    threads[self].p_join = tid;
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
        return -K_EINVAL; /* no calling thread: cannot own a lock */
    lock_t *L = &locks[lock];
    if (L->owner == tid) {
        /* Retry after a handoff: the lock is already ours. */
        if (threads[tid].pending == P_ACQUIRE)
            threads[tid].pending = P_NONE;
        return 0;
    }
    if (L->owner == K_TID_NONE && L->wq.count == 0) {
        L->owner = tid;
        return 0;
    }
    /* The lock is held, or it is momentarily free but already has waiters:
     * wait in FIFO order and never overtake an older waiter. */
    q_push_back(&L->wq, tid);
    threads[tid].state = K_BLOCKED;
    threads[tid].pending = P_ACQUIRE;
    threads[tid].p_lock = lock;
    if (L->owner == K_TID_NONE)
        handoff(lock); /* a free lock must not stay idle while waiters exist */
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].in_use)
        return -K_EINVAL;
    lock_t *L = &locks[lock];
    if (running_tid == K_TID_NONE || L->owner != running_tid)
        return -K_EPERM;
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

int k_cond_wait(int cond, int lock) {
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].in_use)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].in_use)
        return -K_EINVAL;
    int tid = running_tid;
    if (tid == K_TID_NONE)
        return -K_EINVAL;
    thread_t *t = &threads[tid];
    lock_t *L = &locks[lock];
    if (t->pending == P_COND_LOCK && t->p_cond == cond && t->p_lock == lock) {
        if (L->owner == tid) {
            t->pending = P_NONE; /* the wait completed: lock owned again */
            return 0;
        }
        if (L->owner == K_TID_NONE) {
            /* The lock is free but was not handed over: as a signalled
             * waiter we are its next owner, so take it now. */
            q_remove(&L->wq, tid);
            L->owner = tid;
            t->pending = P_NONE;
            return 0;
        }
        /* Signalled, but the lock has not reached us yet: block again. */
        t->state = K_BLOCKED;
        return K_PENDING;
    }
    if (L->owner != tid)
        return -K_EINVAL; /* must hold the lock */
    L->owner = K_TID_NONE;
    handoff(lock);
    q_push_back(&conds[cond].wq, tid);
    t->state = K_BLOCKED;
    t->pending = P_COND;
    t->p_cond = cond;
    t->p_lock = lock;
    return K_PENDING;
}

int k_cond_signal(int cond) {
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].in_use)
        return 0;
    cond_t *C = &conds[cond];
    if (C->wq.count == 0)
        return 0; /* no waiter: nothing to do */
    int w = q_pop(&C->wq); /* longest-waiting waiter */
    int lock = threads[w].p_lock;
    threads[w].pending = P_COND_LOCK;
    if (lock >= 0 && lock < K_MAX_LOCKS && locks[lock].in_use) {
        lock_t *L = &locks[lock];
        q_push_signalled(&L->wq, w); /* front of the lock's queue */
        if (L->owner == K_TID_NONE)
            handoff(lock); /* the lock is free: hand it over right away */
    }
    wake(w);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].in_use)
        return 0;
    cond_t *C = &conds[cond];
    while (C->wq.count > 0) {
        int w = q_pop(&C->wq); /* FIFO order */
        int lock = threads[w].p_lock;
        threads[w].pending = P_COND_LOCK;
        if (lock >= 0 && lock < K_MAX_LOCKS && locks[lock].in_use) {
            lock_t *L = &locks[lock];
            q_push_signalled(&L->wq, w);
            if (L->owner == K_TID_NONE)
                handoff(lock); /* the lock is free: hand it over right away */
        }
        wake(w);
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
