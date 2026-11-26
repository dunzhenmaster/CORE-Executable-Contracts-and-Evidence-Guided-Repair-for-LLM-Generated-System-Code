#include "kernel.h"

#include <stddef.h>

/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in the fixed tables below.  No allocation, no
 * threads, no signals, no atomics: the only "concurrency" is the caller
 * advancing the machine one thread invocation at a time in k_run().
 */

/* Reason a thread is (or was last) blocked on a call awaiting completion. */
enum {
    WT_NONE = 0,
    WT_LOCK,
    WT_COND,
    WT_JOIN
};

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;       /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED     */
    int in_step;     /* currently being invoked by k_run()            */
    int in_rq;       /* linked into the READY queue                   */
    int wt;          /* WT_* of the pending blocking call, if any     */
    int wt_obj;      /* cond handle / lock handle / joined target tid */
    int wt_lock;     /* lock attached to a pending condition wait     */
    int join_done;   /* pending k_join() has completed                */
    int q_next;      /* next thread in a lock / cond / join queue     */
    int join_head;   /* FIFO of threads blocked in k_join(this tid)   */
    int join_tail;
} tcb;

typedef struct {
    int used;
    int owner;       /* tid or K_TID_NONE */
    int q_head;      /* FIFO of threads waiting to acquire */
    int q_tail;
} lock_obj;

typedef struct {
    int used;
    int q_head;      /* FIFO of threads waiting in k_cond_wait */
    int q_tail;
} cond_obj;

static tcb threads[K_MAX_THREADS];
static lock_obj locks[K_MAX_LOCKS];
static cond_obj conds[K_MAX_CONDS];

/* READY queue: tasks enter at the tail (they have been ready longest at the
 * head), picked from the head. */
static int rq[K_MAX_THREADS];
static int rq_head;
static int rq_len;
static int current = K_TID_NONE;

/* ------------------------------------------------------------------ */
/* READY queue                                                         */
/* ------------------------------------------------------------------ */

static void rq_push(int t)
{
    if (threads[t].in_rq)
        return;
    threads[t].in_rq = 1;
    rq[(rq_head + rq_len) % K_MAX_THREADS] = t;
    rq_len++;
}

static int rq_pop(void)
{
    int t = rq[rq_head];
    rq_head = (rq_head + 1) % K_MAX_THREADS;
    rq_len--;
    threads[t].in_rq = 0;
    return t;
}

static void rq_remove(int t)
{
    int i;

    if (!threads[t].in_rq)
        return;
    for (i = 0; i < rq_len; i++) {
        if (rq[(rq_head + i) % K_MAX_THREADS] == t)
            break;
    }
    if (i < rq_len) {
        for (; i + 1 < rq_len; i++)
            rq[(rq_head + i) % K_MAX_THREADS] =
                rq[(rq_head + i + 1) % K_MAX_THREADS];
        rq_len--;
    }
    threads[t].in_rq = 0;
}

/* Make t runnable.  A thread that is already READY is either queued already
 * or is the thread currently executing its step (it will be re-queued when
 * the step returns), so it must not be queued twice. */
static void make_ready(int t)
{
    if (threads[t].state == K_EXITED || threads[t].state == K_UNUSED)
        return;
    if (threads[t].state == K_READY) {
        if (!threads[t].in_rq && !threads[t].in_step)
            rq_push(t);
        return;
    }
    threads[t].state = K_READY;
    rq_push(t);
}

/* ------------------------------------------------------------------ */
/* Generic FIFO of thread ids (lock / cond / join queues)               */
/* ------------------------------------------------------------------ */

static void q_append(int *head, int *tail, int t)
{
    threads[t].q_next = K_TID_NONE;
    if (*tail == K_TID_NONE)
        *head = t;
    else
        threads[*tail].q_next = t;
    *tail = t;
}

static void q_remove(int *head, int *tail, int t)
{
    int prev = K_TID_NONE;
    int c = *head;

    while (c != K_TID_NONE) {
        if (c == t) {
            if (prev == K_TID_NONE)
                *head = threads[c].q_next;
            else
                threads[prev].q_next = threads[c].q_next;
            if (*tail == c)
                *tail = prev;
            threads[c].q_next = K_TID_NONE;
            return;
        }
        prev = c;
        c = threads[c].q_next;
    }
}

static int q_contains(int head, int t)
{
    int c;

    for (c = head; c != K_TID_NONE; c = threads[c].q_next) {
        if (c == t)
            return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Lock internals                                                      */
/* ------------------------------------------------------------------ */

static int lock_valid(int l)
{
    return l >= 0 && l < K_MAX_LOCKS && locks[l].used;
}

static int cond_valid(int c)
{
    return c >= 0 && c < K_MAX_CONDS && conds[c].used;
}

/* The owner gives up the lock: ownership goes straight to the longest
 * waiting thread (which is woken), otherwise the lock becomes free. */
static void lock_handoff(int l)
{
    int h;

    /* Drop waiters that died while queued (should not happen, but be safe:
     * we never hand a lock to an exited thread). */
    for (;;) {
        h = locks[l].q_head;
        if (h == K_TID_NONE || threads[h].state != K_EXITED)
            break;
        q_remove(&locks[l].q_head, &locks[l].q_tail, h);
    }

    if (locks[l].q_head == K_TID_NONE) {
        locks[l].owner = K_TID_NONE;
        return;
    }

    h = locks[l].q_head;
    q_remove(&locks[l].q_head, &locks[l].q_tail, h);
    locks[l].owner = h;
    make_ready(h);
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].state = K_UNUSED;
        threads[i].in_step = 0;
        threads[i].in_rq = 0;
        threads[i].wt = WT_NONE;
        threads[i].wt_obj = K_TID_NONE;
        threads[i].wt_lock = K_HANDLE_NONE;
        threads[i].join_done = 0;
        threads[i].q_next = K_TID_NONE;
        threads[i].join_head = K_TID_NONE;
        threads[i].join_tail = K_TID_NONE;
        rq[i] = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].used = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].q_head = K_TID_NONE;
        locks[i].q_tail = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        conds[i].used = 0;
        conds[i].q_head = K_TID_NONE;
        conds[i].q_tail = K_TID_NONE;
    }
    rq_head = 0;
    rq_len = 0;
    current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == NULL)
        return K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            rq_remove(i);
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].state = K_READY;
            threads[i].in_step = 0;
            threads[i].wt = WT_NONE;
            threads[i].wt_obj = K_TID_NONE;
            threads[i].wt_lock = K_HANDLE_NONE;
            threads[i].join_done = 0;
            threads[i].q_next = K_TID_NONE;
            threads[i].join_head = K_TID_NONE;
            threads[i].join_tail = K_TID_NONE;
            rq_push(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return threads[tid].state;
}

int k_current(void)
{
    return current;
}

int k_run(int max_steps)
{
    int steps = 0;

    if (max_steps < 0)
        return -1;

    while (steps < max_steps && rq_len > 0) {
        int t = rq_pop();

        if (threads[t].state != K_READY)
            continue;

        current = t;
        threads[t].in_step = 1;
        threads[t].fn(threads[t].arg);
        threads[t].in_step = 0;
        current = K_TID_NONE;

        if (threads[t].state == K_READY && !threads[t].in_rq)
            rq_push(t);

        steps++;
    }
    return steps;
}

void k_yield(void)
{
    int t = current;

    if (t == K_TID_NONE)
        return;
    if (threads[t].state != K_READY)
        return;
    if (!threads[t].in_rq)
        rq_push(t);
}

void k_exit(void)
{
    int t = current;
    int j;
    int l;

    if (t == K_TID_NONE)
        return;

    rq_remove(t);

    /* Detach from every queue we might still be referenced by. */
    for (l = 0; l < K_MAX_LOCKS; l++) {
        if (locks[l].used)
            q_remove(&locks[l].q_head, &locks[l].q_tail, t);
    }
    for (l = 0; l < K_MAX_CONDS; l++) {
        if (conds[l].used)
            q_remove(&conds[l].q_head, &conds[l].q_tail, t);
    }

    threads[t].state = K_EXITED;
    threads[t].wt = WT_NONE;
    threads[t].in_rq = 0;

    /* Wake every thread blocked in k_join(t), in the order they queued. */
    j = threads[t].join_head;
    threads[t].join_head = K_TID_NONE;
    threads[t].join_tail = K_TID_NONE;
    while (j != K_TID_NONE) {
        int next = threads[j].q_next;

        threads[j].q_next = K_TID_NONE;
        threads[j].join_done = 1;
        threads[j].wt = WT_NONE;
        make_ready(j);
        j = next;
    }
}

int k_join(int tid)
{
    int t = current;

    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;
    if (t == K_TID_NONE)
        return -K_EINVAL;
    if (tid == t)
        return -K_EINVAL;

    /* Retry of a join that has already been satisfied. */
    if (threads[t].join_done) {
        threads[t].join_done = 0;
        threads[t].wt = WT_NONE;
        return 0;
    }

    if (threads[tid].state == K_EXITED)
        return 0;
    if (threads[tid].state == K_UNUSED)
        return -K_EINVAL;

    if (!q_contains(threads[tid].join_head, t))
        q_append(&threads[tid].join_head, &threads[tid].join_tail, t);
    threads[t].wt = WT_JOIN;
    threads[t].wt_obj = tid;
    threads[t].wt_lock = K_HANDLE_NONE;
    threads[t].state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* Locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].used) {
            locks[i].used = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].q_head = K_TID_NONE;
            locks[i].q_tail = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int t = current;

    if (!lock_valid(lock))
        return -K_EINVAL;
    if (t == K_TID_NONE)
        return -K_EINVAL;

    /* Already ours (e.g. the acquisition that was handed over after we were
     * woken).  Complete the acquire, but keep a different pending blocking
     * call intact: a waiter released by k_cond_signal()/k_cond_broadcast()
     * re-runs its function, calls k_lock_acquire() first and only then retries
     * k_cond_wait(); clearing WT_COND here would make that retry launch a new
     * wait instead of completing. */
    if (locks[lock].owner == t) {
        if (threads[t].wt == WT_LOCK)
            threads[t].wt = WT_NONE;
        return 0;
    }

    /* Free and nobody queued: take it right away. */
    if (locks[lock].owner == K_TID_NONE && locks[lock].q_head == K_TID_NONE) {
        locks[lock].owner = t;
        if (threads[t].wt == WT_LOCK)
            threads[t].wt = WT_NONE;
        return 0;
    }

    if (!q_contains(locks[lock].q_head, t))
        q_append(&locks[lock].q_head, &locks[lock].q_tail, t);
    threads[t].wt = WT_LOCK;
    threads[t].wt_obj = lock;
    threads[t].wt_lock = lock;
    threads[t].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int t = current;

    if (!lock_valid(lock))
        return -K_EINVAL;
    if (t == K_TID_NONE)
        return -K_EINVAL;
    if (locks[lock].owner != t)
        return -K_EPERM;

    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    /* Unlike acquire/release this is not a blocking call, so it may be used
     * outside a step (contract section 14). */
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].q_head != K_TID_NONE)
        return -K_EBUSY;

    locks[lock].used = 0;
    locks[lock].owner = K_TID_NONE;
    locks[lock].q_head = K_TID_NONE;
    locks[lock].q_tail = K_TID_NONE;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* Condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].used) {
            conds[i].used = 1;
            conds[i].q_head = K_TID_NONE;
            conds[i].q_tail = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

/* Put w at the front of lock l's FIFO wait queue.  Waiters woken together by
 * one broadcast keep their relative order: the first of the batch goes before
 * everyone already queued, each later one directly behind its predecessor. */
static void lock_queue_push_front(int l, int w, int last[K_MAX_LOCKS])
{
    if (last[l] == K_TID_NONE) {
        threads[w].q_next = locks[l].q_head;
        locks[l].q_head = w;
        if (locks[l].q_tail == K_TID_NONE)
            locks[l].q_tail = w;
    } else {
        int p = last[l];

        threads[w].q_next = threads[p].q_next;
        threads[p].q_next = w;
        if (locks[l].q_tail == p)
            locks[l].q_tail = w;
    }
    last[l] = w;
}

/* A condition-variable waiter has been signalled: move it to the front of its
 * lock's wait queue.  Per the contract it keeps K_BLOCKED until it actually
 * owns the lock (exactly like a thread queued by k_lock_acquire); only a free
 * lock is taken over immediately, which also makes it READY so its retried
 * k_cond_wait() can complete. */
static void wake_waiter(int w, int last[K_MAX_LOCKS])
{
    int l = threads[w].wt_lock;

    if (!lock_valid(l)) {
        /* The lock vanished; just let the waiter run so it can observe the
         * situation itself. */
        make_ready(w);
        return;
    }

    if (locks[l].owner == K_TID_NONE && locks[l].q_head == K_TID_NONE &&
        last[l] == K_TID_NONE) {
        locks[l].owner = w;
        make_ready(w);
        return;
    }

    lock_queue_push_front(l, w, last);
}

static void last_reset(int last[K_MAX_LOCKS])
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++)
        last[i] = K_TID_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int t = current;

    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;
    if (t == K_TID_NONE)
        return -K_EINVAL;

    /* Retry of a wait that was signalled: complete once the lock is held. */
    if (threads[t].wt == WT_COND && threads[t].wt_obj == cond &&
        threads[t].wt_lock == lock) {
        if (locks[lock].owner == t) {
            threads[t].wt = WT_NONE;
            return 0;
        }
        if (!q_contains(locks[lock].q_head, t))
            q_append(&locks[lock].q_head, &locks[lock].q_tail, t);
        threads[t].state = K_BLOCKED;
        return K_PENDING;
    }

    /* First wait: only the lock's owner may wait on the condition. */
    if (locks[lock].owner != t)
        return -K_EINVAL;

    q_append(&conds[cond].q_head, &conds[cond].q_tail, t);
    threads[t].wt = WT_COND;
    threads[t].wt_obj = cond;
    threads[t].wt_lock = lock;

    /* Release the lock exactly as k_lock_release() would. */
    lock_handoff(lock);

    threads[t].state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int last[K_MAX_LOCKS];
    int w;

    if (!cond_valid(cond))
        return -K_EINVAL;
    /* Not a blocking call: it may be called outside a step (section 14). */

    for (;;) {
        w = conds[cond].q_head;
        if (w == K_TID_NONE || threads[w].state != K_EXITED)
            break;
        q_remove(&conds[cond].q_head, &conds[cond].q_tail, w);
    }
    if (w == K_TID_NONE)
        return 0;

    q_remove(&conds[cond].q_head, &conds[cond].q_tail, w);
    last_reset(last);
    wake_waiter(w, last);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int last[K_MAX_LOCKS];
    int batch[K_MAX_THREADS];
    int n = 0;
    int w;
    int i;

    if (!cond_valid(cond))
        return -K_EINVAL;
    /* Not a blocking call: it may be called outside a step (section 14). */

    for (w = conds[cond].q_head; w != K_TID_NONE; w = threads[w].q_next) {
        if (threads[w].state == K_EXITED)
            continue;
        if (n < K_MAX_THREADS)
            batch[n++] = w;
    }
    conds[cond].q_head = K_TID_NONE;
    conds[cond].q_tail = K_TID_NONE;

    last_reset(last);
    for (i = 0; i < n; i++)
        wake_waiter(batch[i], last);
    return 0;
}

int k_cond_destroy(int cond)
{
    int w;

    if (!cond_valid(cond))
        return -K_EINVAL;
    /* Not a blocking call: it may be called outside a step (section 14). */

    for (;;) {
        w = conds[cond].q_head;
        if (w == K_TID_NONE || threads[w].state != K_EXITED)
            break;
        q_remove(&conds[cond].q_head, &conds[cond].q_tail, w);
    }
    if (conds[cond].q_head != K_TID_NONE)
        return -K_EBUSY;

    conds[cond].used = 0;
    conds[cond].q_head = K_TID_NONE;
    conds[cond].q_tail = K_TID_NONE;
    return 0;
}
