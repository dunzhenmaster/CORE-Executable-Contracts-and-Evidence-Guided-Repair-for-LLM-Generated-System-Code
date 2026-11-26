#include "kernel.h"

#include <string.h>

/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in fixed tables.  Every thread is UNUSED, READY,
 * BLOCKED or EXITED.  A READY thread carries a monotonically increasing
 * "sequence" stamp; the READY thread with the smallest stamp has been READY the
 * longest and therefore runs next (ties, which in practice never happen because
 * stamps are unique, are broken by the smaller tid).
 *
 * A thread blocked in k_cond_wait() keeps wait_cond/wait_lock/signaled so that
 * the retried call can be recognised no matter what else the thread does in
 * between (e.g. retrying k_lock_acquire first).  Once a waiter has been
 * signalled it is either the lock owner or sits at the head of the lock's
 * queue, so the retry returns 0 as soon as ownership is held.
 */

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    unsigned long seq;
    int wait_cond;   /* cond handle whose queue we are on / were signalled from */
    int wait_lock;   /* lock paired with that condition wait                      */
    int signaled;    /* the condition wait has been signalled (left the queue)    */
    int rescheduled; /* k_yield() already re-queued us within this step           */
    int join_target; /* tid this thread is blocked on in k_join(), or -1          */
    int join_done;   /* the join target exited; the retry must return 0           */
    int joiners[K_MAX_THREADS];
    int njoiners;
} k_thread_entry;

typedef struct {
    int used;
    int owner;
    int q[K_MAX_THREADS];
    int n;
} k_lock_entry;

typedef struct {
    int used;
    int q[K_MAX_THREADS];
    int n;
} k_cond_entry;

static k_thread_entry threads[K_MAX_THREADS];
static k_lock_entry locks[K_MAX_LOCKS];
static k_cond_entry conds[K_MAX_CONDS];
static unsigned long seq_counter;
static int current_tid;

/* ------------------------------------------------------------------ */
/* small FIFO helpers over fixed arrays of tids                        */
/* ------------------------------------------------------------------ */

static void q_push_back(int *q, int *n, int v)
{
    if (*n >= K_MAX_THREADS) return;
    q[*n] = v;
    (*n)++;
}

static int q_pop_front(int *q, int *n)
{
    int v = q[0];
    int i;

    for (i = 1; i < *n; i++) q[i - 1] = q[i];
    (*n)--;
    return v;
}

static void q_push_front(int *q, int *n, int v)
{
    int i;

    if (*n >= K_MAX_THREADS) return;
    for (i = *n; i > 0; i--) q[i] = q[i - 1];
    q[0] = v;
    (*n)++;
}

static int q_contains(const int *q, int n, int v)
{
    int i;

    for (i = 0; i < n; i++) {
        if (q[i] == v) return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* internal helpers                                                    */
/* ------------------------------------------------------------------ */

static int in_step(void)
{
    return current_tid != K_TID_NONE;
}

static int lock_ok(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && locks[h].used;
}

static int cond_ok(int h)
{
    return h >= 0 && h < K_MAX_CONDS && conds[h].used;
}

static int valid_tid(int tid)
{
    return tid >= 0 && tid < K_MAX_THREADS;
}

static void make_ready(int t)
{
    threads[t].state = K_READY;
    threads[t].seq = ++seq_counter;
}

/* Give ownership to the longest waiting thread (FIFO), or just free the lock. */
static void lock_handoff(int h)
{
    k_lock_entry *l = &locks[h];

    if (l->n == 0) {
        l->owner = K_TID_NONE;
        return;
    }
    l->owner = q_pop_front(l->q, &l->n);
    make_ready(l->owner);
}

/* Move a condition waiter onto its lock: immediate ownership if it is free,
 * otherwise to the head of the lock's FIFO queue.  A waiter that has to queue
 * for the lock stays BLOCKED (it must not run, let alone be considered to hold
 * the lock, before ownership is actually handed to it); only a waiter that
 * takes ownership immediately becomes READY. */
static void cond_grant(int t)
{
    k_thread_entry *w = &threads[t];
    k_lock_entry *l = &locks[w->wait_lock];

    w->signaled = 1;
    if (l->owner == K_TID_NONE) {
        l->owner = t;
        make_ready(t);
    } else {
        q_push_front(l->q, &l->n, t);
    }
}

/* ------------------------------------------------------------------ */
/* lifecycle                                                           */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    int i;

    memset(threads, 0, sizeof threads);
    memset(locks, 0, sizeof locks);
    memset(conds, 0, sizeof conds);

    for (i = 0; i < K_MAX_THREADS; i++) {
        threads[i].state = K_UNUSED;
        threads[i].wait_cond = K_HANDLE_NONE;
        threads[i].wait_lock = K_HANDLE_NONE;
        threads[i].join_target = K_TID_NONE;
        threads[i].join_done = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].owner = K_TID_NONE;
    }
    seq_counter = 0;
    current_tid = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int t;

    if (fn == NULL) return K_TID_NONE;

    for (t = 0; t < K_MAX_THREADS; t++) {
        if (threads[t].state == K_UNUSED || threads[t].state == K_EXITED) break;
    }
    if (t >= K_MAX_THREADS) return K_TID_NONE;

    threads[t].fn = fn;
    threads[t].arg = arg;
    threads[t].state = K_READY;
    threads[t].seq = ++seq_counter;
    threads[t].wait_cond = K_HANDLE_NONE;
    threads[t].wait_lock = K_HANDLE_NONE;
    threads[t].signaled = 0;
    threads[t].rescheduled = 0;
    threads[t].join_target = K_TID_NONE;
    threads[t].join_done = 0;
    threads[t].njoiners = 0;
    return t;
}

int k_state(int tid)
{
    if (!valid_tid(tid)) return K_UNUSED;
    return threads[tid].state;
}

int k_current(void)
{
    return current_tid;
}

static int pick_ready(void)
{
    int best = K_TID_NONE;
    int t;

    for (t = 0; t < K_MAX_THREADS; t++) {
        if (threads[t].state != K_READY) continue;
        if (best == K_TID_NONE) {
            best = t;
            continue;
        }
        if (threads[t].seq < threads[best].seq ||
            (threads[t].seq == threads[best].seq && t < best)) {
            best = t;
        }
    }
    return best;
}

int k_run(int max_steps)
{
    int steps = 0;

    if (max_steps < 0) return -1;
    if (in_step()) return 0; /* never re-enter a step */

    while (steps < max_steps) {
        int t = pick_ready();
        k_thread_entry *th;

        if (t == K_TID_NONE) break;
        th = &threads[t];

        current_tid = t;
        th->rescheduled = 0;
        th->fn(th->arg);
        current_tid = K_TID_NONE;

        /* A plain return keeps the thread READY, but at the back of the queue. */
        if (th->state == K_READY && !th->rescheduled) {
            th->seq = ++seq_counter;
        }
        steps++;
    }
    return steps;
}

void k_yield(void)
{
    k_thread_entry *me;

    if (!in_step()) return;
    me = &threads[current_tid];
    if (me->state != K_READY) return;
    me->seq = ++seq_counter;
    me->rescheduled = 1;
}

void k_exit(void)
{
    int i;
    k_thread_entry *me;

    if (!in_step()) return;

    me = &threads[current_tid];
    me->state = K_EXITED;
    me->wait_cond = K_HANDLE_NONE;
    me->wait_lock = K_HANDLE_NONE;
    me->signaled = 0;

    /* Wake everyone blocked in k_join() on this thread, in FIFO order. */
    for (i = 0; i < me->njoiners; i++) {
        int j = me->joiners[i];
        threads[j].join_done = 1;
        make_ready(j);
    }
    me->njoiners = 0;
}

int k_join(int tid)
{
    k_thread_entry *me;

    /* Joining requires a step context, even for an already exited target. */
    if (!in_step()) return -K_EINVAL;
    if (!valid_tid(tid)) return -K_EINVAL;
    if (tid == current_tid) return -K_EINVAL;

    me = &threads[current_tid];
    if (me->join_done && me->join_target == tid) {
        me->join_done = 0;
        me->join_target = K_TID_NONE;
        return 0;
    }

    if (threads[tid].state == K_EXITED) return 0;
    if (threads[tid].state == K_UNUSED) return -K_EINVAL;
    if (!q_contains(threads[tid].joiners, threads[tid].njoiners, current_tid)) {
        q_push_back(threads[tid].joiners, &threads[tid].njoiners, current_tid);
    }
    me->join_target = tid;
    me->join_done = 0;
    me->state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void)
{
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

int k_lock_acquire(int lock)
{
    k_lock_entry *l;

    if (!lock_ok(lock)) return -K_EINVAL;
    if (!in_step()) return -K_EINVAL;

    l = &locks[lock];

    /* Ownership may already have been handed to us while we were blocked. */
    if (l->owner == current_tid) return 0;

    if (l->owner == K_TID_NONE) {
        l->owner = current_tid;
        return 0;
    }

    /* No barging: a READY thread that is not in the queue must not get in
     * front of the waiters already queued (and ownership is only given away
     * here by k_lock_release / k_cond_signal, both of which queue waiters). */
    if (!q_contains(l->q, l->n, current_tid)) {
        q_push_back(l->q, &l->n, current_tid);
    }
    threads[current_tid].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    k_lock_entry *l;

    if (!lock_ok(lock)) return -K_EINVAL;
    if (!in_step()) return -K_EINVAL;

    l = &locks[lock];
    if (l->owner != current_tid) return -K_EPERM;

    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    k_lock_entry *l;

    /* destroy may be called outside a step (contract §14). */
    if (!lock_ok(lock)) return -K_EINVAL;

    l = &locks[lock];
    if (l->owner != K_TID_NONE || l->n != 0) return -K_EBUSY;

    l->used = 0;
    l->owner = K_TID_NONE;
    l->n = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_ok(lock)) return K_TID_NONE;
    return locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void)
{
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

int k_cond_wait(int cond, int lock)
{
    k_cond_entry *c;
    k_lock_entry *l;
    k_thread_entry *me;

    if (!in_step()) return -K_EINVAL;

    me = &threads[current_tid];

    if (me->wait_cond != K_HANDLE_NONE) {
        /* Retry of an outstanding wait (we can only be running because it was
         * signalled and the lock has been handed to us): it completes as soon
         * as we hold the paired lock again.  The condition itself is not
         * consulted any more, so a signal is never lost even if the condition
         * object is destroyed in the meantime. */
        int wl = me->wait_lock;

        if (me->signaled && lock_ok(wl) && locks[wl].owner == current_tid) {
            me->wait_cond = K_HANDLE_NONE;
            me->wait_lock = K_HANDLE_NONE;
            me->signaled = 0;
            return 0;
        }
        me->state = K_BLOCKED; /* still waiting behind the current owner */
        return K_PENDING;
    }

    if (!cond_ok(cond) || !lock_ok(lock)) return -K_EINVAL;

    l = &locks[lock];

    /* First call: the caller must own the lock. */
    if (l->owner != current_tid) return -K_EINVAL;

    c = &conds[cond];
    if (!q_contains(c->q, c->n, current_tid)) {
        q_push_back(c->q, &c->n, current_tid);
    }
    me->wait_cond = cond;
    me->wait_lock = lock;
    me->signaled = 0;

    /* Release the lock, handing it on to the queue head if anyone waits. */
    lock_handoff(lock);
    me->state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    k_cond_entry *c;

    /* signal may be called outside a step (contract §14). */
    if (!cond_ok(cond)) return -K_EINVAL;

    c = &conds[cond];
    if (c->n == 0) return 0; /* nobody waiting: not remembered */

    cond_grant(q_pop_front(c->q, &c->n));
    return 0;
}

int k_cond_broadcast(int cond)
{
    k_cond_entry *c;
    int waiters[K_MAX_THREADS];
    int pending[K_MAX_THREADS];
    int n;
    int npending = 0;
    int i;

    /* broadcast may be called outside a step (contract §14). */
    if (!cond_ok(cond)) return -K_EINVAL;

    c = &conds[cond];
    if (c->n == 0) return 0;

    n = c->n;
    for (i = 0; i < n; i++) waiters[i] = c->q[i];
    c->n = 0;

    /* FIFO order: only the oldest waiter whose lock is free takes ownership
     * and becomes READY; every other waiter goes to the head of its lock's
     * queue and stays BLOCKED until the lock is handed to it. */
    for (i = 0; i < n; i++) {
        int t = waiters[i];
        k_lock_entry *l = &locks[threads[t].wait_lock];

        threads[t].signaled = 1;
        if (l->owner == K_TID_NONE) {
            l->owner = t;
            make_ready(t);
        } else {
            pending[npending++] = t;
        }
    }

    /* Prepending in reverse keeps the waiters of each lock in FIFO order. */
    for (i = npending - 1; i >= 0; i--) {
        int t = pending[i];
        k_lock_entry *l = &locks[threads[t].wait_lock];
        q_push_front(l->q, &l->n, t);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    k_cond_entry *c;

    /* destroy may be called outside a step (contract §14). */
    if (!cond_ok(cond)) return -K_EINVAL;

    c = &conds[cond];
    if (c->n != 0) return -K_EBUSY;

    c->used = 0;
    c->n = 0;
    return 0;
}
