#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in the fixed-size static tables below. There is no
 * system allocator, no thread creation, no signals, no atomics.
 *
 * Scheduling (contract section 2): the READY thread with the smallest
 * readiness sequence runs next; sequences are handed out strictly in order,
 * and the scheduler scans tids ascending so equal sequences break to the
 * lower tid. Every time a thread (re-)enters READY it receives a fresh
 * sequence, which puts it at the back of the logical FIFO.
 */

typedef struct {
    int       state;          /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void     *arg;
    long      seq;            /* readiness sequence, lower = older */
    int       cwait;          /* 0 idle; 1 sitting in a cond queue;
                                 2 moved out of cond queue, waiting to
                                 re-acquire its lock (wake committed) */
} k_thread_obj;

typedef struct {
    int used;
    int owner;                /* tid or K_TID_NONE */
    int q[K_MAX_THREADS];     /* FIFO of tids blocked on this lock */
    int n;
} k_lock_obj;

typedef struct {
    int used;
    int q[K_MAX_THREADS];     /* FIFO of tids blocked on this cond */
    int qlock[K_MAX_THREADS]; /* lock handle associated with each waiter */
    int n;
} k_cond_obj;

static k_thread_obj k_threads[K_MAX_THREADS];
static k_lock_obj   k_locks[K_MAX_LOCKS];
static k_cond_obj   k_conds[K_MAX_CONDS];

/* join_q[t] is the FIFO of tids blocked in k_join(t). */
static int join_q[K_MAX_THREADS][K_MAX_THREADS];
static int join_n[K_MAX_THREADS];

static int  k_current_tid = K_TID_NONE;
static long k_seq_gen     = 0;

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static void make_ready(int tid)
{
    k_threads[tid].state = K_READY;
    k_threads[tid].seq   = k_seq_gen++;
}

static int q_contains(const int *q, int n, int tid)
{
    for (int i = 0; i < n; i++)
        if (q[i] == tid)
            return 1;
    return 0;
}

static int q_remove_front(int *q, int *np)
{
    int head = q[0];
    for (int i = 1; i < *np; i++)
        q[i - 1] = q[i];
    (*np)--;
    return head;
}

/* Insert tid at the front of a lock wait queue, preserving the order
 * of the existing entries. */
static void lock_q_prepend_one(k_lock_obj *lk, int tid)
{
    for (int i = lk->n; i > 0; i--)
        lk->q[i] = lk->q[i - 1];
    lk->q[0] = tid;
    lk->n++;
}

/* Insert the whole block grp[0..gn-1] at the front of a lock wait queue,
 * keeping the block's internal (FIFO) order. */
static void lock_q_prepend_block(k_lock_obj *lk, const int *grp, int gn)
{
    for (int i = lk->n - 1; i >= 0; i--)
        lk->q[i + gn] = lk->q[i];
    for (int i = 0; i < gn; i++)
        lk->q[i] = grp[i];
    lk->n += gn;
}

static int lock_valid(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && k_locks[h].used;
}

static int cond_valid(int h)
{
    return h >= 0 && h < K_MAX_CONDS && k_conds[h].used;
}

/*
 * A condition waiter has been removed from its condition queue and must now
 * join its lock's wait queue at the front. If the lock is free the waiter
 * takes ownership immediately and becomes READY; otherwise it stays
 * BLOCKED at the queue head (contract sections 6.10/6.11).
 */
static void cond_waker_to_lock(int tid, int lh)
{
    k_lock_obj *lk = &k_locks[lh];

    if (lk->owner == K_TID_NONE) {
        lk->owner = tid;
        make_ready(tid);
    } else {
        lock_q_prepend_one(lk, tid);
    }
}

/* ------------------------------------------------------------------ */
/* Threads / scheduler                                                 */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    for (int i = 0; i < K_MAX_THREADS; i++) {
        k_threads[i].state = K_UNUSED;
        k_threads[i].fn    = 0;
        k_threads[i].arg   = 0;
        k_threads[i].seq   = 0;
        k_threads[i].cwait = 0;
        join_n[i]          = 0;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        k_locks[i].used  = 0;
        k_locks[i].owner = K_TID_NONE;
        k_locks[i].n     = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        k_conds[i].used = 0;
        k_conds[i].n    = 0;
    }
    k_current_tid = K_TID_NONE;
    k_seq_gen     = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    if (fn == 0)
        return K_TID_NONE;

    /* Lowest free slot first, so an exited slot is reusable. */
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (k_threads[i].state == K_UNUSED) {
            k_threads[i].fn  = fn;
            k_threads[i].arg = arg;
            k_threads[i].cwait = 0;
            make_ready(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return k_threads[tid].state;
}

int k_current(void)
{
    return k_current_tid;
}

int k_run(int max_steps)
{
    if (max_steps < 0)
        return -1;

    int steps = 0;

    while (steps < max_steps) {
        int pick = K_TID_NONE;

        /* Oldest READY thread; ascending tid scan breaks ties to the
         * lower tid (contract section 2). */
        for (int i = 0; i < K_MAX_THREADS; i++) {
            if (k_threads[i].state != K_READY)
                continue;
            if (pick == K_TID_NONE || k_threads[i].seq < k_threads[pick].seq)
                pick = i;
        }

        if (pick == K_TID_NONE)
            break; /* no READY thread: blocked threads need a READY one */

        k_current_tid = pick;
        k_threads[pick].fn(k_threads[pick].arg);
        k_current_tid = K_TID_NONE;

        /* A plain return (and k_yield) leaves the thread READY: it goes to
         * the back of the FIFO. BLOCKED / EXITED threads are left alone. */
        if (k_threads[pick].state == K_READY)
            k_threads[pick].seq = k_seq_gen++;

        steps++;
    }

    return steps;
}

void k_yield(void)
{
    /* Outside a step: no effect. Inside a step: k_run() re-sequences every
     * thread that is still READY after its function returns, which is
     * exactly the "move to the back" semantics of yield. */
}

void k_exit(void)
{
    if (k_current_tid == K_TID_NONE)
        return; /* no effect outside a step */

    int tid = k_current_tid;
    k_threads[tid].state = K_EXITED;

    /* Wake every joiner, in the order they entered k_join (section 3). */
    for (int i = 0; i < join_n[tid]; i++) {
        int j = join_q[tid][i];
        if (k_threads[j].state == K_BLOCKED)
            make_ready(j);
    }
    join_n[tid] = 0;
}

int k_join(int tid)
{
    /* Section 14: outside a step this is always -K_EINVAL, even when the
     * target has already exited. */
    if (k_current_tid == K_TID_NONE)
        return -K_EINVAL;

    if (tid < 0 || tid >= K_MAX_THREADS ||
        k_threads[tid].state == K_UNUSED)
        return -K_EINVAL;

    if (tid == k_current_tid)
        return -K_EINVAL;

    if (k_threads[tid].state == K_EXITED)
        return 0; /* completed immediately, inside a step */

    /* Block the caller; do not double-enqueue on a retry. */
    if (!q_contains(join_q[tid], join_n[tid], k_current_tid) &&
        join_n[tid] < K_MAX_THREADS) {
        join_q[tid][join_n[tid]++] = k_current_tid;
    }
    k_threads[k_current_tid].state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* Locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void)
{
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!k_locks[i].used) {
            k_locks[i].used  = 1;
            k_locks[i].owner = K_TID_NONE;
            k_locks[i].n     = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    if (k_current_tid == K_TID_NONE || !lock_valid(lock))
        return -K_EINVAL;

    k_lock_obj *lk = &k_locks[lock];

    if (lk->owner == k_current_tid)
        return 0;

    if (lk->owner == K_TID_NONE) {
        /* Invariant: a free lock has an empty wait queue, so there is no
         * head waiter that could be overtaken (section 5.4). */
        lk->owner = k_current_tid;
        return 0;
    }

    /* Held by someone else: join the FIFO once, then block. */
    if (!q_contains(lk->q, lk->n, k_current_tid))
        lk->q[lk->n++] = k_current_tid;
    k_threads[k_current_tid].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (k_current_tid == K_TID_NONE || !lock_valid(lock))
        return -K_EINVAL;

    k_lock_obj *lk = &k_locks[lock];

    if (lk->owner != k_current_tid)
        return -K_EPERM; /* state unchanged */

    if (lk->n > 0) {
        /* Direct handoff to the head of the FIFO (section 5.3). */
        int w = q_remove_front(lk->q, &lk->n);
        lk->owner = w;
        make_ready(w); /* its retried acquire returns 0 */
    } else {
        lk->owner = K_TID_NONE;
    }
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;

    k_lock_obj *lk = &k_locks[lock];
    if (lk->owner != K_TID_NONE || lk->n != 0)
        return -K_EBUSY; /* state unchanged */

    lk->used = 0; /* slot reusable by a later create */
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return k_locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* Condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void)
{
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!k_conds[i].used) {
            k_conds[i].used = 1;
            k_conds[i].n    = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    if (k_current_tid == K_TID_NONE || !cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;

    k_lock_obj *lk = &k_locks[lock];

    if (lk->owner != k_current_tid)
        return -K_EINVAL; /* caller must hold the lock; state unchanged */

    /* Retry after a committed wake: the lock is owned again, so the wait
     * completes with the lock held (section 6.9). */
    if (k_threads[k_current_tid].cwait == 2) {
        k_threads[k_current_tid].cwait = 0;
        return 0;
    }

    /* First wait (cwait == 0). cwait == 1 cannot reach here: such a thread
     * is still in a condition queue and therefore BLOCKED, never invoked. */

    k_cond_obj *cv = &k_conds[cond];
    if (!q_contains(cv->q, cv->n, k_current_tid)) {
        cv->q[cv->n]     = k_current_tid;
        cv->qlock[cv->n] = lock;
        cv->n++;
    }
    k_threads[k_current_tid].cwait = 1;

    /* Release the lock following the ordinary release rule (section 5.3). */
    if (lk->n > 0) {
        int w = q_remove_front(lk->q, &lk->n);
        lk->owner = w;
        make_ready(w);
    } else {
        lk->owner = K_TID_NONE;
    }

    k_threads[k_current_tid].state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;

    k_cond_obj *cv = &k_conds[cond];
    if (cv->n == 0)
        return 0; /* no waiter: nothing is remembered */

    int w  = cv->q[0];
    int lh = cv->qlock[0];
    (void)q_remove_front(cv->q, &cv->n);

    k_threads[w].cwait = 2; /* wake committed; waits only for the lock */
    cond_waker_to_lock(w, lh);
    return 0;
}

int k_cond_broadcast(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;

    k_cond_obj *cv = &k_conds[cond];
    int n = cv->n;
    if (n == 0)
        return 0;

    /* Snapshot every waiter in FIFO order, then empty the condition queue. */
    int ws[K_MAX_THREADS];
    int ls[K_MAX_THREADS];
    for (int i = 0; i < n; i++) {
        ws[i] = cv->q[i];
        ls[i] = cv->qlock[i];
        k_threads[ws[i]].cwait = 2;
    }
    cv->n = 0;

    /* Move waiters to their lock queues, grouped per lock while preserving
     * the condition FIFO order inside each group (section 6.11). */
    for (int i = 0; i < n; i++) {
        if (ws[i] < 0)
            continue;

        int lh = ls[i];
        int grp[K_MAX_THREADS];
        int gn = 0;

        for (int j = i; j < n; j++) {
            if (ws[j] >= 0 && ls[j] == lh) {
                grp[gn++] = ws[j];
                ws[j] = -1;
            }
        }

        k_lock_obj *lk = &k_locks[lh];
        if (lk->owner == K_TID_NONE) {
            /* Only the group head takes the free lock and becomes READY;
             * the rest stay BLOCKED, queued behind it in FIFO order. */
            lk->owner = grp[0];
            make_ready(grp[0]);
            if (gn > 1)
                lock_q_prepend_block(lk, &grp[1], gn - 1);
        } else {
            lock_q_prepend_block(lk, grp, gn);
        }
    }

    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;

    if (k_conds[cond].n != 0)
        return -K_EBUSY;

    k_conds[cond].used = 0;
    return 0;
}
