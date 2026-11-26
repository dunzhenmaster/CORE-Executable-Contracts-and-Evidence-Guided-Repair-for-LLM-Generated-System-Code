#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in the fixed tables below; there is no heap
 * allocation, no real threading, no signals.
 *
 * Scheduling: every time a thread becomes READY it is stamped with the next
 * value of a monotonic counter.  k_run() always invokes the READY thread with
 * the oldest stamp (FIFO).  Stamps are unique, and the ascending-tid scan
 * would break a (thus impossible) tie in favour of the lower tid anyway.  A
 * thread that returns from its function, or calls k_yield(), is re-stamped,
 * i.e. it goes to the back of the READY queue.
 *
 * Blocking calls (k_lock_acquire, k_cond_wait, k_join) record what the caller
 * waits for in its slot, mark it K_BLOCKED and return K_PENDING.  Per the
 * contract in kernel.h the thread function then returns immediately; once the
 * thread is woken it is invoked again and the retried call completes (or
 * blocks again).
 */

enum {
    PEND_NONE = 0,
    PEND_ACQUIRE,    /* queued on wait_lock, waiting for ownership        */
    PEND_COND_WAIT,  /* blocked in k_cond_wait on (wait_cond, wait_lock)  */
    PEND_JOIN,       /* blocked in k_join on wait_join                    */
    PEND_JOIN_DONE   /* woken: wait_join has exited; the retry returns 0  */
};

typedef struct {
    k_thread_fn fn;
    void       *arg;
    int         state;      /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED  */
    long        ready_seq;  /* stamp of the last transition to READY      */
    int         pending;
    int         wait_lock;  /* lock handle of the pending call, else -1   */
    int         wait_cond;  /* cond handle of the pending call, else -1   */
    int         wait_join;  /* tid being joined, else -1                  */
} thread_slot;

typedef struct {
    int used;
    int owner;                  /* owning tid, or K_TID_NONE              */
    int queue[K_MAX_THREADS];   /* FIFO waiters; queue[0] waits longest   */
    int qn;
} lock_slot;

typedef struct {
    int used;
    int waiters[K_MAX_THREADS]; /* FIFO of threads blocked in k_cond_wait */
    int wn;
} cond_slot;

static thread_slot k_threads[K_MAX_THREADS];
static lock_slot   k_locks[K_MAX_LOCKS];
static cond_slot   k_conds[K_MAX_CONDS];

static int  k_cur;  /* tid being invoked in the current step, else -1 */
static long k_seq;  /* readiness stamps                               */

/* ------------------------------------------------------------------ */
/* Internal helpers                                                    */
/* ------------------------------------------------------------------ */

static int lock_handle_valid(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && k_locks[h].used;
}

static int cond_handle_valid(int h)
{
    return h >= 0 && h < K_MAX_CONDS && k_conds[h].used;
}

static void make_ready(int tid)
{
    k_threads[tid].state = K_READY;
    k_threads[tid].ready_seq = ++k_seq;
}

static int lock_contains(const lock_slot *l, int tid)
{
    int i;
    for (i = 0; i < l->qn; i++)
        if (l->queue[i] == tid)
            return 1;
    return 0;
}

static void lock_push_back(lock_slot *l, int tid)
{
    l->queue[l->qn++] = tid;
}

static void lock_push_front(lock_slot *l, int tid)
{
    int i;
    for (i = l->qn; i > 0; i--)
        l->queue[i] = l->queue[i - 1];
    l->queue[0] = tid;
    l->qn++;
}

static void lock_remove(lock_slot *l, int tid)
{
    int i, j;
    for (i = 0; i < l->qn; i++) {
        if (l->queue[i] == tid) {
            for (j = i + 1; j < l->qn; j++)
                l->queue[j - 1] = l->queue[j];
            l->qn--;
            return;
        }
    }
}

static int lock_pop_front(lock_slot *l)
{
    int tid = l->queue[0];
    int i;
    for (i = 1; i < l->qn; i++)
        l->queue[i - 1] = l->queue[i];
    l->qn--;
    return tid;
}

static void cond_push_back(cond_slot *c, int tid)
{
    c->waiters[c->wn++] = tid;
}

static int cond_pop_front(cond_slot *c)
{
    int tid = c->waiters[0];
    int i;
    for (i = 1; i < c->wn; i++)
        c->waiters[i - 1] = c->waiters[i];
    c->wn--;
    return tid;
}

static void cond_remove(cond_slot *c, int tid)
{
    int i;
    for (i = 0; i < c->wn; i++) {
        if (c->waiters[i] == tid) {
            int j;
            for (j = i + 1; j < c->wn; j++)
                c->waiters[j - 1] = c->waiters[j];
            c->wn--;
            return;
        }
    }
}

/*
 * Drop every trace of a pending blocking call: leave the lock queue and the
 * condition's waiter list the thread may still be recorded in.
 */
static void cancel_pending(int tid)
{
    thread_slot *t = &k_threads[tid];

    if (t->wait_lock >= 0 && t->wait_lock < K_MAX_LOCKS)
        lock_remove(&k_locks[t->wait_lock], tid);
    if (t->wait_cond >= 0 && t->wait_cond < K_MAX_CONDS)
        cond_remove(&k_conds[t->wait_cond], tid);
    t->pending = PEND_NONE;
    t->wait_lock = K_HANDLE_NONE;
    t->wait_cond = K_HANDLE_NONE;
    t->wait_join = K_TID_NONE;
}

/*
 * The current owner of `lk` gives the lock up.  Ownership goes straight to
 * the longest-waiting queued thread, if any (a woken thread cannot be
 * overtaken by a thread that is merely READY); the recipient becomes READY.
 * An acquire-waiter's pending record is cleared: its retried
 * k_lock_acquire() finds it already owner and returns 0.  A cond-waiter keeps
 * its record: its retried k_cond_wait() completes once it owns the lock.
 */
static void lock_release_owned(int lk)
{
    lock_slot *l = &k_locks[lk];
    int w = K_TID_NONE;

    if (l->qn > 0)
        w = lock_pop_front(l);
    l->owner = w;
    if (w != K_TID_NONE) {
        thread_slot *t = &k_threads[w];
        if (t->pending == PEND_ACQUIRE) {
            t->pending = PEND_NONE;
            t->wait_lock = K_HANDLE_NONE;
        }
        make_ready(w);
    }
}

/*
 * Signal: move the longest-waiting waiter of `c` forward.  It becomes READY
 * and is put at the front of its lock's queue — or takes the lock outright if
 * the lock is free, because a free lock will never be "released" into the
 * queue and the waiter must not be overtaken.  Its pending record stays so
 * that the retried k_cond_wait() completes once it owns the lock.
 */
static void cond_wake_one(int c)
{
    cond_slot *cd = &k_conds[c];
    int t, lk;

    if (cd->wn == 0)
        return;
    t = cond_pop_front(cd);
    lk = k_threads[t].wait_lock;
    if (lk >= 0 && lk < K_MAX_LOCKS && k_locks[lk].used) {
        if (k_locks[lk].owner == K_TID_NONE)
            k_locks[lk].owner = t;
        else
            lock_push_front(&k_locks[lk], t);
    }
    make_ready(t);
}

/*
 * Broadcast: every waiter becomes READY and, per lock, keeps FIFO order ahead
 * of the lock's existing queue.  Waiters are collected in FIFO order; a free
 * lock is handed to the first (longest-waiting) waiter on it, and the rest
 * are pushed at the front of their lock's queue walking backwards, which
 * preserves FIFO order per lock.
 */
static void cond_wake_all(int c)
{
    cond_slot *cd = &k_conds[c];
    int tmp[K_MAX_THREADS];
    int n = 0;
    int i;

    while (cd->wn > 0)
        tmp[n++] = cond_pop_front(cd);
    for (i = 0; i < n; i++) {
        int lk = k_threads[tmp[i]].wait_lock;
        if (lk >= 0 && lk < K_MAX_LOCKS && k_locks[lk].used &&
            k_locks[lk].owner == K_TID_NONE) {
            k_locks[lk].owner = tmp[i];
            make_ready(tmp[i]);
            tmp[i] = K_TID_NONE;
        }
    }
    for (i = n - 1; i >= 0; i--) {
        int lk;
        if (tmp[i] == K_TID_NONE)
            continue;
        lk = k_threads[tmp[i]].wait_lock;
        if (lk >= 0 && lk < K_MAX_LOCKS && k_locks[lk].used)
            lock_push_front(&k_locks[lk], tmp[i]);
        make_ready(tmp[i]);
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    int i;

    k_cur = K_TID_NONE;
    k_seq = 0;
    for (i = 0; i < K_MAX_THREADS; i++) {
        k_threads[i].fn = 0;
        k_threads[i].arg = 0;
        k_threads[i].state = K_UNUSED;
        k_threads[i].ready_seq = 0;
        k_threads[i].pending = PEND_NONE;
        k_threads[i].wait_lock = K_HANDLE_NONE;
        k_threads[i].wait_cond = K_HANDLE_NONE;
        k_threads[i].wait_join = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        k_locks[i].used = 0;
        k_locks[i].owner = K_TID_NONE;
        k_locks[i].qn = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        k_conds[i].used = 0;
        k_conds[i].wn = 0;
    }
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == 0)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        thread_slot *t = &k_threads[i];
        if (t->state == K_UNUSED || t->state == K_EXITED) {
            t->fn = fn;
            t->arg = arg;
            t->pending = PEND_NONE;
            t->wait_lock = K_HANDLE_NONE;
            t->wait_cond = K_HANDLE_NONE;
            t->wait_join = K_TID_NONE;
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
    return k_cur;
}

int k_run(int max_steps)
{
    int done = 0;

    if (max_steps < 0)
        return -1;
    while (done < max_steps) {
        int next = K_TID_NONE;
        int t;
        thread_slot *th;

        for (t = 0; t < K_MAX_THREADS; t++) {
            if (k_threads[t].state == K_READY &&
                (next == K_TID_NONE ||
                 k_threads[t].ready_seq < k_threads[next].ready_seq))
                next = t;
        }
        if (next == K_TID_NONE)
            break;  /* no READY thread: blocked ones stay blocked */
        th = &k_threads[next];
        k_cur = next;
        th->fn(th->arg);
        k_cur = K_TID_NONE;
        if (th->state == K_READY)
            make_ready(next);   /* plain return: back of the READY queue */
        done++;
    }
    return done;
}

void k_yield(void)
{
    if (k_cur < 0)
        return;
    make_ready(k_cur);  /* stays READY, goes to the back of the queue */
}

void k_exit(void)
{
    int t = k_cur;
    int i;

    if (t < 0)
        return;  /* outside a step: no effect */
    cancel_pending(t);
    k_threads[t].state = K_EXITED;
    k_cur = K_TID_NONE;
    /* wake every thread joined on this one; its retried k_join returns 0 */
    for (i = 0; i < K_MAX_THREADS; i++) {
        thread_slot *j = &k_threads[i];
        if (j->state == K_BLOCKED && j->pending == PEND_JOIN &&
            j->wait_join == t) {
            j->pending = PEND_JOIN_DONE;
            make_ready(i);
        }
    }
}

int k_join(int tid)
{
    thread_slot *t;
    int caller = k_cur;

    if (caller < 0)
        return -K_EINVAL;
    t = &k_threads[caller];
    if (t->pending == PEND_JOIN_DONE && tid == t->wait_join) {
        /* the joined thread exited while we were waiting for our turn */
        t->pending = PEND_NONE;
        t->wait_join = K_TID_NONE;
        return 0;
    }
    if (tid < 0 || tid >= K_MAX_THREADS || k_threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (tid == caller)
        return -K_EINVAL;
    if (k_threads[tid].state == K_EXITED)
        return 0;
    cancel_pending(caller);
    t->pending = PEND_JOIN;
    t->wait_join = tid;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!k_locks[i].used) {
            k_locks[i].used = 1;
            k_locks[i].owner = K_TID_NONE;
            k_locks[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    lock_slot *l;
    thread_slot *t;
    int caller;

    if (!lock_handle_valid(lock))
        return -K_EINVAL;
    caller = k_cur;
    if (caller < 0)
        return -K_EINVAL;
    t = &k_threads[caller];
    l = &k_locks[lock];
    if (t->pending == PEND_ACQUIRE && t->wait_lock == lock) {
        /* retry of a blocked acquire */
        if (l->owner == caller) {
            t->pending = PEND_NONE;
            t->wait_lock = K_HANDLE_NONE;
            return 0;
        }
        if (l->owner == K_TID_NONE) {
            /* defensive: free lock with nobody to release it into the queue */
            lock_remove(l, caller);
            l->owner = caller;
            t->pending = PEND_NONE;
            t->wait_lock = K_HANDLE_NONE;
            return 0;
        }
        if (!lock_contains(l, caller))
            lock_push_back(l, caller);
        t->state = K_BLOCKED;
        return K_PENDING;
    }
    cancel_pending(caller);
    if (l->owner == caller)
        return 0;
    if (l->owner == K_TID_NONE && l->qn == 0) {
        l->owner = caller;
        return 0;
    }
    if (!lock_contains(l, caller))
        lock_push_back(l, caller);
    t->pending = PEND_ACQUIRE;
    t->wait_lock = lock;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int caller;

    if (!lock_handle_valid(lock))
        return -K_EINVAL;
    caller = k_cur;
    if (caller < 0 || k_locks[lock].owner != caller)
        return -K_EPERM;
    lock_release_owned(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    int i;

    if (!lock_handle_valid(lock))
        return -K_EINVAL;
    if (k_locks[lock].owner != K_TID_NONE || k_locks[lock].qn > 0)
        return -K_EBUSY;
    /* threads still inside k_cond_wait on this lock also hold a reference */
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (k_threads[i].state != K_UNUSED &&
            k_threads[i].pending == PEND_COND_WAIT &&
            k_threads[i].wait_lock == lock)
            return -K_EBUSY;
    }
    k_locks[lock].used = 0;
    k_locks[lock].owner = K_TID_NONE;
    k_locks[lock].qn = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_handle_valid(lock))
        return K_TID_NONE;
    return k_locks[lock].owner;
}

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!k_conds[i].used) {
            k_conds[i].used = 1;
            k_conds[i].wn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    lock_slot *l;
    cond_slot *c;
    thread_slot *t;
    int caller;

    if (!cond_handle_valid(cond))
        return -K_EINVAL;
    if (!lock_handle_valid(lock))
        return -K_EINVAL;
    caller = k_cur;
    if (caller < 0)
        return -K_EINVAL;
    t = &k_threads[caller];
    l = &k_locks[lock];
    c = &k_conds[cond];
    if (t->pending == PEND_COND_WAIT && t->wait_cond == cond &&
        t->wait_lock == lock) {
        /* retry of a signalled waiter that has not got the lock back yet */
        if (l->owner == caller) {
            t->pending = PEND_NONE;
            t->wait_cond = K_HANDLE_NONE;
            t->wait_lock = K_HANDLE_NONE;
            return 0;
        }
        if (l->owner == K_TID_NONE) {
            /* defensive: free lock with nobody to release it into the queue */
            lock_remove(l, caller);
            l->owner = caller;
            t->pending = PEND_NONE;
            t->wait_cond = K_HANDLE_NONE;
            t->wait_lock = K_HANDLE_NONE;
            return 0;
        }
        if (!lock_contains(l, caller))
            lock_push_front(l, caller);  /* keep the handoff priority */
        t->state = K_BLOCKED;
        return K_PENDING;
    }
    if (l->owner != caller)
        return -K_EINVAL;  /* must be called by the owner of the lock */
    cancel_pending(caller);
    cond_push_back(c, caller);
    t->pending = PEND_COND_WAIT;
    t->wait_cond = cond;
    t->wait_lock = lock;
    lock_release_owned(lock);  /* hands the lock to the next queued thread */
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    if (!cond_handle_valid(cond))
        return -K_EINVAL;
    cond_wake_one(cond);
    return 0;
}

int k_cond_broadcast(int cond)
{
    if (!cond_handle_valid(cond))
        return -K_EINVAL;
    cond_wake_all(cond);
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_handle_valid(cond))
        return -K_EINVAL;
    if (k_conds[cond].wn > 0)
        return -K_EBUSY;
    k_conds[cond].used = 0;
    k_conds[cond].wn = 0;
    return 0;
}
