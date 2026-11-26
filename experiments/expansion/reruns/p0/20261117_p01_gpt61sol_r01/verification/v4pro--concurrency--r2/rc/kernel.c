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
    P_JOIN_DONE   /* target exited; completion survives target slot reuse */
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
static waitq_t  joiners[K_MAX_THREADS];

static int           running_tid = K_TID_NONE;
static unsigned long seq_counter;

/* --- waiter-queue helpers (tiny ring buffers) --- */

static int q_contains(const waitq_t *q, int tid) {
    for (int i = 0; i < q->count; i++) {
        if (q->buf[(q->head + i) % K_MAX_THREADS] == tid)
            return 1;
    }
    return 0;
}

static void q_push_back(waitq_t *q, int tid) {
    if (q_contains(q, tid))
        return;
    q->buf[(q->head + q->count) % K_MAX_THREADS] = tid;
    q->count++;
}

static void q_push_front(waitq_t *q, int tid) {
    if (q_contains(q, tid))
        return;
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
        joiners[i].head = 0;
        joiners[i].count = 0;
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
    for (int i = 0; i < K_MAX_THREADS; i++)
        q_remove(&joiners[i], tid);
    /* Preserve join arrival order, not tid order. Latch completion so a
     * subsequent spawn reusing this tid cannot make these joins block again. */
    while (joiners[tid].count > 0) {
        int w = q_pop(&joiners[tid]);
        if (threads[w].state == K_BLOCKED &&
            threads[w].pending == P_JOIN && threads[w].p_join == tid) {
            threads[w].pending = P_JOIN_DONE;
            wake(w);
        }
    }
}

int k_join(int tid) {
    int self = running_tid;
    if (self == K_TID_NONE || tid < 0 || tid >= K_MAX_THREADS ||
        threads[tid].state == K_UNUSED || tid == self)
        return -K_EINVAL;
    if ((threads[self].pending == P_JOIN_DONE &&
         threads[self].p_join == tid) || threads[tid].state == K_EXITED) {
        threads[self].pending = P_NONE;
        return 0;
    }
    q_push_back(&joiners[tid], self);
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
    int tid = running_tid;
    if (tid == K_TID_NONE || lock < 0 || lock >= K_MAX_LOCKS ||
        !locks[lock].in_use)
        return -K_EINVAL;
    lock_t *L = &locks[lock];
    if (L->owner == tid) {
        /* Retry after a handoff: the lock is already ours. */
        if (threads[tid].pending == P_ACQUIRE && threads[tid].p_lock == lock)
            threads[tid].pending = P_NONE;
        return 0;
    }
    if (L->owner == K_TID_NONE) {
        L->owner = tid;
        return 0;
    }
    q_push_back(&L->wq, tid);
    threads[tid].state = K_BLOCKED;
    threads[tid].pending = P_ACQUIRE;
    threads[tid].p_lock = lock;
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (running_tid == K_TID_NONE || lock < 0 || lock >= K_MAX_LOCKS ||
        !locks[lock].in_use)
        return -K_EINVAL;
    lock_t *L = &locks[lock];
    if (L->owner != running_tid)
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
        /* Signalled, but the lock has not reached us yet: block again. */
        t->state = K_BLOCKED;
        return K_PENDING;
    }
    if (L->owner != tid)
        return -K_EINVAL; /* must hold the lock */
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
        return 0; /* no waiter: nothing to do */
    int w = q_pop(&C->wq); /* longest-waiting waiter */
    int lock = threads[w].p_lock;
    q_push_front(&locks[lock].wq, w);
    threads[w].pending = P_COND_LOCK;
    /* A notification is not a wakeup until ownership is available. */
    if (locks[lock].owner == K_TID_NONE)
        handoff(lock);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].in_use)
        return -K_EINVAL;
    cond_t *C = &conds[cond];
    int waiters[K_MAX_THREADS];
    int count = 0;
    while (C->wq.count > 0)
        waiters[count++] = q_pop(&C->wq);
    /* Prepend the whole batch, not each waiter in forward order. Delay
     * handoffs until the queues are complete, including for free locks. */
    for (int i = count; i > 0; i--) {
        int w = waiters[i - 1];
        q_push_front(&locks[threads[w].p_lock].wq, w);
        threads[w].pending = P_COND_LOCK;
    }
    /* Perform free-lock handoffs in condition FIFO order, even when this
     * condition has waiters using different locks. */
    for (int i = 0; i < count; i++) {
        int lock = threads[waiters[i]].p_lock;
        if (locks[lock].owner == K_TID_NONE)
            handoff(lock);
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
