#include "kernel.h"

/*
 * Deterministic cooperative kernel: fixed tables only, no allocator, no
 * real threads, no signals.  All bookkeeping lives in the statics below.
 *
 * Scheduling: every transition into K_READY stamps the thread with a
 * monotonically increasing sequence number; the READY thread with the
 * oldest stamp runs next (ties broken by the lower tid).  A thread that
 * returns from its step, or calls k_yield(), is re-stamped (goes to the
 * back of the READY queue).
 *
 * Locks: at most one owner.  Acquire on a held lock parks the caller in
 * the lock's FIFO queue; release hands ownership directly to the queue
 * head, so a woken thread cannot be overtaken by a merely READY thread.
 *
 * Condition variables: k_cond_wait() releases the lock and parks the
 * caller on the cond's FIFO queue.  Signal/broadcast move waiters to the
 * FRONT of their lock's queue (FIFO order preserved); when the lock comes
 * back to a waiter, its pending k_cond_wait() completes, returning 0 with
 * the lock owned again.
 */

enum {
    OP_NONE = 0,  /* not registered on any wait queue */
    OP_LOCK,      /* parked in k_lock_acquire(): in the lock's queue */
    OP_COND,      /* parked in k_cond_wait(): on the cond's queue / lock's queue */
    OP_JOIN       /* parked in k_join(): waiting for join_target to exit */
};

struct k_thread {
    k_thread_fn fn;
    void *arg;
    int state;                     /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    unsigned long long ready_seq;  /* stamp of the last transition to READY */
    int blocked_op;                /* what a blocked thread waits for */
    int wait_lock;                 /* lock of a blocked acquire / cond wait */
    int wait_cond;                 /* cond of a blocked cond wait */
    int join_target;               /* tid being joined (OP_JOIN) */
    int cond_grant;                /* cond wait satisfied: lock was handed back */
};

struct k_lock_obj {
    int used;
    int owner;                     /* owning tid, or K_TID_NONE */
    int q[K_MAX_THREADS];          /* FIFO of tids waiting for ownership */
    int qlen;
};

struct k_cond_obj {
    int used;
    int w[K_MAX_THREADS];          /* FIFO of tids waiting on the cond */
    int wlen;
};

static struct k_thread   kt_threads[K_MAX_THREADS];
static struct k_lock_obj kt_locks[K_MAX_LOCKS];
static struct k_cond_obj kt_conds[K_MAX_CONDS];

static int g_current = K_TID_NONE;  /* tid being invoked, K_TID_NONE outside a step */
static unsigned long long g_seq;    /* READY-stamp counter */
static int g_yielded;               /* current step already called k_yield() */

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */

static int lock_valid(int l)
{
    return l >= 0 && l < K_MAX_LOCKS && kt_locks[l].used;
}

static int cond_valid(int c)
{
    return c >= 0 && c < K_MAX_CONDS && kt_conds[c].used;
}

/* Mark a thread READY as of now (youngest in the READY queue). */
static void make_ready(int tid)
{
    kt_threads[tid].state = K_READY;
    kt_threads[tid].ready_seq = ++g_seq;
}

static int lock_has_queued(int l, int tid)
{
    for (int i = 0; i < kt_locks[l].qlen; i++)
        if (kt_locks[l].q[i] == tid)
            return 1;
    return 0;
}

static int cond_has_waiter(int c, int tid)
{
    for (int i = 0; i < kt_conds[c].wlen; i++)
        if (kt_conds[c].w[i] == tid)
            return 1;
    return 0;
}

static void lock_enqueue(int l, int tid)
{
    kt_locks[l].q[kt_locks[l].qlen++] = tid;
}

static void lock_push_front(int l, int tid)
{
    for (int i = kt_locks[l].qlen; i > 0; i--)
        kt_locks[l].q[i] = kt_locks[l].q[i - 1];
    kt_locks[l].q[0] = tid;
    kt_locks[l].qlen++;
}

static int cond_dequeue(int c)
{
    int tid = kt_conds[c].w[0];
    for (int i = 1; i < kt_conds[c].wlen; i++)
        kt_conds[c].w[i - 1] = kt_conds[c].w[i];
    kt_conds[c].wlen--;
    return tid;
}

static void cond_enqueue(int c, int tid)
{
    kt_conds[c].w[kt_conds[c].wlen++] = tid;
}

/*
 * Give the lock to the longest-waiting queued thread, if any.  A signalled
 * condition waiter (blocked_op == OP_COND) receives it with its wait marked
 * satisfied; a plain acquire waiter just becomes the owner.
 */
static void lock_handoff(int l)
{
    struct k_lock_obj *lk = &kt_locks[l];

    if (lk->qlen == 0) {
        lk->owner = K_TID_NONE;
        return;
    }
    int w = lk->q[0];
    for (int i = 1; i < lk->qlen; i++)
        lk->q[i - 1] = lk->q[i];
    lk->qlen--;
    lk->owner = w;
    if (kt_threads[w].blocked_op == OP_COND)
        kt_threads[w].cond_grant = 1;
    kt_threads[w].blocked_op = OP_NONE;
    if (kt_threads[w].state == K_BLOCKED)
        make_ready(w);          /* already READY (signalled): keep its stamp */
}

/* ------------------------------------------------------------------ */
/* Threads                                                             */

void k_init(void)
{
    for (int i = 0; i < K_MAX_THREADS; i++) {
        kt_threads[i].fn = 0;
        kt_threads[i].arg = 0;
        kt_threads[i].state = K_UNUSED;
        kt_threads[i].ready_seq = 0;
        kt_threads[i].blocked_op = OP_NONE;
        kt_threads[i].wait_lock = K_HANDLE_NONE;
        kt_threads[i].wait_cond = K_HANDLE_NONE;
        kt_threads[i].join_target = K_TID_NONE;
        kt_threads[i].cond_grant = 0;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        kt_locks[i].used = 0;
        kt_locks[i].owner = K_TID_NONE;
        kt_locks[i].qlen = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        kt_conds[i].used = 0;
        kt_conds[i].wlen = 0;
    }
    g_current = K_TID_NONE;
    g_seq = 0;
    g_yielded = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    if (fn == 0)
        return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        struct k_thread *t = &kt_threads[i];

        if (t->state != K_UNUSED && t->state != K_EXITED)
            continue;           /* exited slots are reusable */
        t->fn = fn;
        t->arg = arg;
        t->blocked_op = OP_NONE;
        t->wait_lock = K_HANDLE_NONE;
        t->wait_cond = K_HANDLE_NONE;
        t->join_target = K_TID_NONE;
        t->cond_grant = 0;
        make_ready(i);
        return i;
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return kt_threads[tid].state;
}

int k_current(void)
{
    return g_current;
}

int k_run(int max_steps)
{
    if (max_steps < 0)
        return -1;
    int executed = 0;
    while (executed < max_steps) {
        int cur = -1;
        for (int i = 0; i < K_MAX_THREADS; i++) {
            if (kt_threads[i].state != K_READY)
                continue;
            if (cur < 0 || kt_threads[i].ready_seq < kt_threads[cur].ready_seq)
                cur = i;        /* oldest READY wins; ties keep lower tid */
        }
        if (cur < 0)
            break;              /* nothing READY: blocked threads stay parked */

        k_thread_fn fn = kt_threads[cur].fn;
        void *arg = kt_threads[cur].arg;
        g_yielded = 0;
        g_current = cur;
        fn(arg);
        /*
         * A plain return also sends the thread to the back of the READY
         * queue; k_yield() already re-stamped it.  A thread that blocked
         * (K_BLOCKED) or exited (K_EXITED) during the step is left alone.
         */
        if (kt_threads[cur].state == K_READY && !g_yielded)
            kt_threads[cur].ready_seq = ++g_seq;
        g_current = K_TID_NONE;
        executed++;
    }
    return executed;
}

void k_yield(void)
{
    int cur = g_current;

    if (cur < 0 || kt_threads[cur].state != K_READY)
        return;                 /* outside a step / already parked: no effect */
    kt_threads[cur].ready_seq = ++g_seq;    /* to the back of the READY queue */
    g_yielded = 1;
}

void k_exit(void)
{
    int cur = g_current;

    if (cur < 0)
        return;                 /* outside a step: no effect */
    kt_threads[cur].state = K_EXITED;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (kt_threads[i].state == K_BLOCKED && kt_threads[i].blocked_op == OP_JOIN &&
            kt_threads[i].join_target == cur) {
            kt_threads[i].blocked_op = OP_NONE;
            kt_threads[i].join_target = K_TID_NONE;
            make_ready(i);
        }
    }
    g_current = K_TID_NONE;
}

int k_join(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS || kt_threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    int cur = g_current;
    if (tid == cur)
        return -K_EINVAL;       /* joining the caller itself */
    if (kt_threads[tid].state == K_EXITED)
        return 0;               /* already exited: return immediately */
    if (cur < 0)
        return -K_EINVAL;       /* no caller outside a step to park */
    kt_threads[cur].blocked_op = OP_JOIN;
    kt_threads[cur].join_target = tid;
    kt_threads[cur].state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* Locks                                                               */

int k_lock_create(void)
{
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!kt_locks[i].used) {
            kt_locks[i].used = 1;
            kt_locks[i].owner = K_TID_NONE;
            kt_locks[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    int cur = g_current;
    if (cur < 0)
        return -K_EINVAL;       /* no caller outside a step */
    struct k_lock_obj *lk = &kt_locks[lock];

    if (lk->owner == cur)
        return 0;               /* already owned (incl. after a handoff) */
    if (lock_has_queued(lock, cur)) {
        kt_threads[cur].state = K_BLOCKED;   /* defensive: already parked */
        return K_PENDING;
    }
    if (lk->owner == K_TID_NONE) {
        lk->owner = cur;
        return 0;
    }
    lock_enqueue(lock, cur);    /* FIFO behind earlier waiters */
    kt_threads[cur].blocked_op = OP_LOCK;
    kt_threads[cur].wait_lock = lock;
    kt_threads[cur].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    int cur = g_current;
    if (cur < 0 || kt_locks[lock].owner != cur)
        return -K_EPERM;        /* not the owner (or no caller at all) */
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    struct k_lock_obj *lk = &kt_locks[lock];

    if (lk->owner != K_TID_NONE || lk->qlen > 0)
        return -K_EBUSY;
    /* condition waiters still hold this lock as their wait lock */
    for (int i = 0; i < K_MAX_THREADS; i++)
        if (kt_threads[i].blocked_op == OP_COND && kt_threads[i].wait_lock == lock)
            return -K_EBUSY;
    lk->used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return kt_locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* Condition variables                                                 */

int k_cond_create(void)
{
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!kt_conds[i].used) {
            kt_conds[i].used = 1;
            kt_conds[i].wlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

/* A pending cond wait whose lock was handed back: complete it. */
static int cond_wait_complete(int cur, int cond, int lock)
{
    struct k_thread *t = &kt_threads[cur];

    if (!t->cond_grant || t->wait_cond != cond || t->wait_lock != lock)
        return 0;
    if (kt_locks[lock].owner != cur)
        return 0;
    t->cond_grant = 0;
    t->wait_cond = K_HANDLE_NONE;
    t->wait_lock = K_HANDLE_NONE;
    t->blocked_op = OP_NONE;
    return 1;
}

/*
 * Wake one cond waiter.  If its lock is free (already released), the waiter
 * takes ownership at once; otherwise it is later queued at the front of the
 * lock's queue by cond_wake_enqueue().
 */
static void cond_wake_prepare(int w)
{
    int l = kt_threads[w].wait_lock;

    kt_threads[w].blocked_op = OP_COND;     /* still needs the lock back */
    if (lock_valid(l) && kt_locks[l].owner == K_TID_NONE) {
        kt_locks[l].owner = w;
        kt_threads[w].cond_grant = 1;
        kt_threads[w].blocked_op = OP_NONE;
    }
    if (kt_threads[w].state == K_BLOCKED)
        make_ready(w);
}

static void cond_wake_enqueue(int w)
{
    if (kt_threads[w].blocked_op != OP_COND)
        return;                 /* got the lock directly */
    int l = kt_threads[w].wait_lock;
    if (lock_valid(l))
        lock_push_front(l, w);  /* front: cannot be overtaken */
}

int k_cond_wait(int cond, int lock)
{
    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;
    int cur = g_current;
    if (cur < 0)
        return -K_EINVAL;       /* no caller outside a step */
    struct k_thread *t = &kt_threads[cur];

    if (cond_wait_complete(cur, cond, lock))
        return 0;               /* signalled, and the lock came back */

    if (kt_locks[lock].owner == cur) {
        /* fresh wait: release the lock (handing it on), then park on cond */
        t->cond_grant = 0;
        lock_handoff(lock);
        cond_enqueue(cond, cur);
        t->blocked_op = OP_COND;
        t->wait_cond = cond;
        t->wait_lock = lock;
        t->state = K_BLOCKED;
        return K_PENDING;
    }
    if (t->blocked_op == OP_COND && t->wait_cond == cond &&
        t->wait_lock == lock && lock_has_queued(lock, cur)) {
        t->state = K_BLOCKED;   /* signalled; waits for the handoff */
        return K_PENDING;
    }
    if (cond_has_waiter(cond, cur)) {
        t->state = K_BLOCKED;   /* defensive: already registered */
        return K_PENDING;
    }
    return -K_EINVAL;           /* not the owner and no pending wait */
}

int k_cond_signal(int cond)
{
    if (!cond_valid(cond))
        return 0;               /* per header: signal reports 0 */
    if (kt_conds[cond].wlen == 0)
        return 0;               /* no waiter: nothing to do */
    int w = cond_dequeue(cond); /* longest-waiting waiter */
    cond_wake_prepare(w);
    cond_wake_enqueue(w);
    return 0;
}

int k_cond_broadcast(int cond)
{
    if (!cond_valid(cond))
        return 0;               /* per header: broadcast reports 0 */
    struct k_cond_obj *cv = &kt_conds[cond];
    int n = cv->wlen;
    int tmp[K_MAX_THREADS];

    for (int i = 0; i < n; i++)
        tmp[i] = cv->w[i];
    cv->wlen = 0;
    /* wake everyone in FIFO order (oldest waiter gets the oldest stamp) */
    for (int i = 0; i < n; i++)
        cond_wake_prepare(tmp[i]);
    /* then queue them at the front of their locks; inserting in reverse
     * keeps the waiters in FIFO order ahead of any plain acquirers */
    for (int i = n - 1; i >= 0; i--)
        cond_wake_enqueue(tmp[i]);
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (kt_conds[cond].wlen > 0)
        return -K_EBUSY;
    kt_conds[cond].used = 0;
    return 0;
}
