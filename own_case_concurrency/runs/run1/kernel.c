/*
 * kernel.c -- deterministic cooperative kernel (see kernel.h for the model).
 *
 * All bookkeeping is held in fixed tables.  There is no real concurrency and
 * no dynamic allocation: the caller drives the system with k_run(), which
 * invokes one READY thread function per step.
 *
 * Scheduling: a plain FIFO run queue.  A thread that returns from its function
 * (or yields) is appended at the back; the head runs next.  Blocked threads
 * leave the run queue entirely and are never invoked while blocked, so a
 * blocking call is always re-entered from a fresh invocation of the thread
 * function, which is exactly the K_PENDING retry protocol of kernel.h.
 */

#include "kernel.h"

/* Kinds of pending (blocking) operation recorded on a thread. */
#define PD_NONE 0
#define PD_LOCK 1
#define PD_COND 2
#define PD_JOIN 3

typedef struct {
    k_thread_fn fn;
    void       *arg;
    int         state;     /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED   */
    int         in_runq;   /* currently linked in the run queue           */
    int         pend;      /* PD_NONE / PD_LOCK / PD_COND / PD_JOIN       */
    int         pend_a;    /* lock handle, cond handle, or target tid     */
    int         pend_b;    /* lock handle tied to a cond wait             */
    unsigned    pend_gen;  /* target slot generation recorded by k_join   */
    unsigned    gen;       /* this slot's generation, bumped on each spawn*/
} kthread_t;

typedef struct {
    int used;
    int owner;             /* owner tid, or K_TID_NONE when free          */
    int q[K_MAX_THREADS];  /* FIFO of waiting tids                        */
    int n;
} klock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];  /* FIFO of waiting tids                        */
    int n;
} kcond_t;

static kthread_t threads[K_MAX_THREADS];
static klock_t   locks[K_MAX_LOCKS];
static kcond_t   conds[K_MAX_CONDS];
static int       runq[K_MAX_THREADS];  /* run queue, head at index 0 */
static int       runq_n;
static int       cur;                  /* tid being invoked, else K_TID_NONE */
static unsigned  gen_next;             /* monotonic slot-generation source */

/* ------------------------------------------------------------------ */
/* small FIFO helpers over tid arrays                                  */
/* ------------------------------------------------------------------ */

static void q_push_back(int *q, int *n, int v) {
    if (*n < K_MAX_THREADS) q[(*n)++] = v;
}

static int q_pop_front(int *q, int *n) {
    int v = q[0];
    int i;
    for (i = 1; i < *n; i++) q[i - 1] = q[i];
    (*n)--;
    return v;
}

static int q_pop_back(int *q, int *n) {
    return q[--(*n)];
}

static void q_push_front(int *q, int *n, int v) {
    int i;
    if (*n >= K_MAX_THREADS) return;
    for (i = *n; i > 0; i--) q[i] = q[i - 1];
    q[0] = v;
    (*n)++;
}

static void q_remove(int *q, int *n, int v) {
    int i, j;
    for (i = 0; i < *n; i++) {
        if (q[i] == v) {
            for (j = i + 1; j < *n; j++) q[j - 1] = q[j];
            (*n)--;
            return;
        }
    }
}

/* ------------------------------------------------------------------ */
/* run queue / thread state transitions                                */
/* ------------------------------------------------------------------ */

static void ready_push(int tid) {
    kthread_t *t = &threads[tid];
    if (t->in_runq) return;
    if (runq_n >= K_MAX_THREADS) return;
    runq[runq_n++] = tid;
    t->in_runq = 1;
}

static int ready_pop(void) {
    int tid = runq[0];
    int i;
    for (i = 1; i < runq_n; i++) runq[i - 1] = runq[i];
    runq_n--;
    threads[tid].in_runq = 0;
    return tid;
}

/* Make a blocked thread READY and put it at the back of the run queue. */
static void wake_thread(int tid) {
    threads[tid].state = K_READY;
    ready_push(tid);
}

/* Block a thread: it leaves the run queue and is not invoked again until
 * something explicitly wakes it. */
static void block_thread(int tid) {
    threads[tid].state = K_BLOCKED;
    threads[tid].in_runq = 0;
    q_remove(runq, &runq_n, tid);
}

/* Hand a free lock to its longest-waiting waiter, if any. */
static void lock_grant(klock_t *L) {
    int tid;
    if (L->owner != K_TID_NONE) return;
    if (L->n == 0) return;
    tid = q_pop_front(L->q, &L->n);
    L->owner = tid;
    wake_thread(tid);
}

/* ------------------------------------------------------------------ */
/* lifecycle                                                           */
/* ------------------------------------------------------------------ */

void k_init(void) {
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        threads[i].fn = 0;
        threads[i].arg = 0;
        threads[i].state = K_UNUSED;
        threads[i].in_runq = 0;
        threads[i].pend = PD_NONE;
        threads[i].pend_a = K_HANDLE_NONE;
        threads[i].pend_b = K_HANDLE_NONE;
        threads[i].pend_gen = 0;
        threads[i].gen = 0;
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
    runq_n = 0;
    cur = K_TID_NONE;
    gen_next = 1;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int tid = K_TID_NONE;
    int i;

    if (fn == 0) return K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            tid = i;
            break;
        }
    }
    if (tid == K_TID_NONE) return K_TID_NONE;

    threads[tid].fn = fn;
    threads[tid].arg = arg;
    threads[tid].in_runq = 0;
    threads[tid].pend = PD_NONE;
    threads[tid].pend_a = K_HANDLE_NONE;
    threads[tid].pend_b = K_HANDLE_NONE;
    threads[tid].pend_gen = 0;
    threads[tid].gen = gen_next++;
    threads[tid].state = K_READY;
    ready_push(tid);
    return tid;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return threads[tid].state;
}

int k_current(void) {
    return cur;
}

int k_run(int max_steps) {
    int n = 0;

    if (max_steps < 0) return -1;

    while (n < max_steps && runq_n > 0) {
        int tid = ready_pop();
        kthread_t *t = &threads[tid];

        cur = tid;
        t->fn(t->arg);
        cur = K_TID_NONE;
        n++;

        if (t->state == K_READY) {
            /* The function returned without blocking or exiting: the thread
             * stays READY and goes to the back of the run queue. */
            ready_push(tid);
        }
    }
    return n;
}

void k_yield(void) {
    /* Returning from the step already places the caller at the back of the
     * run queue, which is exactly what yielding means here. */
    if (cur < 0) return;
    threads[cur].in_runq = 0;   /* re-enqueued (at the back) by k_run */
}

void k_exit(void) {
    int tid = cur;
    int i;

    if (tid < 0) return;

    /* Defensive cleanup so a misbehaving thread cannot wedge the kernel. */
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].used) continue;
        q_remove(locks[i].q, &locks[i].n, tid);
        if (locks[i].owner == tid) {
            locks[i].owner = K_TID_NONE;
            lock_grant(&locks[i]);
        }
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (conds[i].used) q_remove(conds[i].q, &conds[i].n, tid);
    }

    /* Wake everyone waiting to join us. */
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (i == tid) continue;
        if (threads[i].state == K_BLOCKED &&
            threads[i].pend == PD_JOIN &&
            threads[i].pend_a == tid) {
            /* Pending state is kept: the retry completes using the target's
             * EXITED state (or its slot generation, if it is recycled). */
            wake_thread(i);
        }
    }

    threads[tid].state = K_EXITED;
    threads[tid].in_runq = 0;
    threads[tid].pend = PD_NONE;
    threads[tid].pend_a = K_HANDLE_NONE;
    threads[tid].pend_b = K_HANDLE_NONE;
    q_remove(runq, &runq_n, tid);
}

int k_join(int tid) {
    int t;
    kthread_t *jt;

    if (tid < 0 || tid >= K_MAX_THREADS) return -K_EINVAL;
    if (threads[tid].state == K_UNUSED) return -K_EINVAL;

    /* A join on an already exited thread completes at once (also from
     * outside a step). */
    if (threads[tid].state == K_EXITED) return 0;

    t = cur;
    if (t < 0) return -K_EINVAL;
    if (t == tid) return -K_EINVAL;

    jt = &threads[t];
    if (jt->pend == PD_JOIN && jt->pend_a == tid) {
        /* Retried after being woken: the target exited (its slot may have
         * been recycled since, which the generation check catches). */
        if (threads[tid].state == K_EXITED ||
            threads[tid].gen != jt->pend_gen) {
            jt->pend = PD_NONE;
            jt->pend_a = K_HANDLE_NONE;
            return 0;
        }
        /* Target still alive: stay blocked rather than spinning. */
        block_thread(t);
        return K_PENDING;
    }

    jt->pend = PD_JOIN;
    jt->pend_a = tid;
    jt->pend_gen = threads[tid].gen;
    block_thread(t);
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* locks                                                               */
/* ------------------------------------------------------------------ */

static int lock_valid(int lock) {
    return lock >= 0 && lock < K_MAX_LOCKS && locks[lock].used;
}

int k_lock_create(void) {
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].used) {
            locks[i].used = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    int t;
    klock_t *L;
    kthread_t *tt;

    if (!lock_valid(lock)) return -K_EINVAL;
    t = cur;
    if (t < 0) return -K_EINVAL;

    L = &locks[lock];
    tt = &threads[t];

    if (L->owner == t) {
        /* Already ours -- either we own it outright or it was handed to us
         * while we were blocked, in which case the call now completes. */
        tt->pend = PD_NONE;
        return 0;
    }
    if (L->owner == K_TID_NONE) {
        L->owner = t;
        tt->pend = PD_NONE;
        return 0;
    }

    /* Held: queue in FIFO order (and do not queue twice on a retry). */
    if (!(tt->pend == PD_LOCK && tt->pend_a == lock)) {
        q_push_back(L->q, &L->n, t);
        tt->pend = PD_LOCK;
        tt->pend_a = lock;
    }
    block_thread(t);
    return K_PENDING;
}

int k_lock_release(int lock) {
    int t;
    klock_t *L;

    if (!lock_valid(lock)) return -K_EINVAL;
    t = cur;
    L = &locks[lock];
    if (t < 0 || L->owner != t) return -K_EPERM;

    L->owner = K_TID_NONE;
    threads[t].pend = PD_NONE;
    lock_grant(L);   /* hand ownership straight to the longest waiter */
    return 0;
}

int k_lock_destroy(int lock) {
    if (!lock_valid(lock)) return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].n > 0) return -K_EBUSY;
    locks[lock].used = 0;
    locks[lock].n = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_valid(lock)) return K_TID_NONE;
    return locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* condition variables                                                 */
/* ------------------------------------------------------------------ */

static int cond_valid(int cond) {
    return cond >= 0 && cond < K_MAX_CONDS && conds[cond].used;
}

int k_cond_create(void) {
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].used) {
            conds[i].used = 1;
            conds[i].n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    int t;
    kthread_t *tt;
    klock_t *L;

    if (!cond_valid(cond)) return -K_EINVAL;
    if (!lock_valid(lock)) return -K_EINVAL;
    t = cur;
    if (t < 0) return -K_EINVAL;

    tt = &threads[t];
    L = &locks[lock];

    if (tt->pend == PD_COND && tt->pend_a == cond && L->owner == t) {
        /* Woken by a signal and handed the lock: the wait is complete. */
        tt->pend = PD_NONE;
        tt->pend_a = K_HANDLE_NONE;
        tt->pend_b = K_HANDLE_NONE;
        return 0;
    }

    if (L->owner != t) return -K_EINVAL;

    /* Fresh wait: enqueue on the condition first, then release the lock so a
     * wakeup can never be lost. */
    tt->pend = PD_COND;
    tt->pend_a = cond;
    tt->pend_b = lock;
    q_push_back(conds[cond].q, &conds[cond].n, t);

    L->owner = K_TID_NONE;
    lock_grant(L);      /* the lock goes to whoever waited longest for it */

    block_thread(t);
    return K_PENDING;
}

int k_cond_signal(int cond) {
    int t, lk;
    kcond_t *C;
    kthread_t *tt;

    if (!cond_valid(cond)) return 0;
    C = &conds[cond];
    if (C->n == 0) return 0;

    t = q_pop_front(C->q, &C->n);       /* longest-waiting waiter */
    tt = &threads[t];
    lk = tt->pend_b;

    if (lk >= 0 && lk < K_MAX_LOCKS && locks[lk].used) {
        /* Move it to the front of the lock's queue; it takes the lock as
         * soon as that lock is released (or immediately, if it is free). */
        q_push_front(locks[lk].q, &locks[lk].n, t);
        lock_grant(&locks[lk]);
    } else {
        tt->pend = PD_NONE;
        wake_thread(t);
    }
    return 0;
}

int k_cond_broadcast(int cond) {
    int touched[K_MAX_LOCKS];
    int ntouched = 0;
    int i;
    kcond_t *C;

    if (!cond_valid(cond)) return 0;
    C = &conds[cond];

    /* Move every waiter to the front of its lock's queue, preserving the
     * condition's FIFO order, then grant.  (Popping from the back while
     * pushing to the front keeps the original order.) */
    while (C->n > 0) {
        int t = q_pop_back(C->q, &C->n);
        kthread_t *tt = &threads[t];
        int lk = tt->pend_b;

        if (lk >= 0 && lk < K_MAX_LOCKS && locks[lk].used) {
            q_push_front(locks[lk].q, &locks[lk].n, t);
            for (i = 0; i < ntouched; i++) {
                if (touched[i] == lk) break;
            }
            if (i == ntouched && ntouched < K_MAX_LOCKS) touched[ntouched++] = lk;
        } else {
            tt->pend = PD_NONE;
            wake_thread(t);
        }
    }

    for (i = 0; i < ntouched; i++) lock_grant(&locks[touched[i]]);
    return 0;
}

int k_cond_destroy(int cond) {
    if (!cond_valid(cond)) return -K_EINVAL;
    if (conds[cond].n > 0) return -K_EBUSY;
    conds[cond].used = 0;
    conds[cond].n = 0;
    return 0;
}
