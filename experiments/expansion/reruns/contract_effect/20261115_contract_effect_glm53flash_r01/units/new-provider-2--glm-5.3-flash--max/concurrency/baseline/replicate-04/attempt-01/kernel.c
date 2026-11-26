/*
 * Deterministic cooperative kernel — implements the contract in kernel.h.
 *
 * All bookkeeping lives in fixed tables and module statics: no system
 * allocator, no threads, no signals.
 *
 * Scheduling: a monotonic stamp records when a thread last became READY;
 * the READY thread with the smallest stamp runs next (FIFO), ties broken
 * by the lower tid. A thread that returns from its function, calls
 * k_yield(), is spawned or gets unblocked goes to the back (fresh stamp).
 *
 * Blocking calls follow the K_PENDING protocol: when re-invoked, the call
 * either completes (the lock came back to the caller, or the join target
 * exited) or blocks again. Queue membership is authoritative: a thread is
 * pushed onto a wait queue only if it is not already in it, so retries
 * never lose their FIFO position.
 */

#include "kernel.h"

#define W_NONE 0
#define W_LOCK 1
#define W_COND 2
#define W_JOIN 3

struct k_thread {
    k_thread_fn   fn;
    void         *arg;
    int           state;       /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    unsigned long ready_stamp; /* monotonic order of becoming READY         */
    int           wait_kind;   /* W_*                                       */
    int           wait_obj;    /* lock handle / cond handle / tid           */
    int           wait_lock;   /* lock handle, meaningful for W_COND        */
};

/* FIFO queue of tids; items[0] is the front (longest waiting). */
struct k_waitq {
    int items[K_MAX_THREADS];
    int count;
};

struct k_lockobj {
    int            used;
    int            owner; /* tid or K_TID_NONE */
    struct k_waitq waiters;
};

struct k_condobj {
    int            used;
    struct k_waitq waiters;
};

static struct k_thread  k_threads[K_MAX_THREADS];
static struct k_lockobj k_locks[K_MAX_LOCKS];
static struct k_condobj k_conds[K_MAX_CONDS];

static int           k_cur;   /* tid being invoked, K_TID_NONE outside a step */
static unsigned long k_stamp; /* monotonic ready-order counter                */
static int           k_inited;

static void k_reset(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        k_threads[i].fn         = 0;
        k_threads[i].arg        = 0;
        k_threads[i].state      = K_UNUSED;
        k_threads[i].ready_stamp = 0;
        k_threads[i].wait_kind  = W_NONE;
        k_threads[i].wait_obj   = K_TID_NONE;
        k_threads[i].wait_lock  = K_HANDLE_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        k_locks[i].used          = 0;
        k_locks[i].owner         = K_TID_NONE;
        k_locks[i].waiters.count = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        k_conds[i].used          = 0;
        k_conds[i].waiters.count = 0;
    }
    k_cur   = K_TID_NONE;
    k_stamp = 0;
}

/* Tables are zeroed statics, but a couple of sentinel fields need their
 * documented non-zero defaults, so initialise lazily on first use too. */
static void k_ensure_init(void)
{
    if (!k_inited) {
        k_reset();
        k_inited = 1;
    }
}

/* ---- wait queue helpers ---- */

static void q_push_back(struct k_waitq *q, int tid)
{
    if (q->count >= K_MAX_THREADS)
        return;
    q->items[q->count++] = tid;
}

static void q_push_front(struct k_waitq *q, int tid)
{
    int i;

    if (q->count >= K_MAX_THREADS)
        return;
    for (i = q->count; i > 0; i--)
        q->items[i] = q->items[i - 1];
    q->items[0] = tid;
    q->count++;
}

static void q_insert_at(struct k_waitq *q, int pos, int tid)
{
    int i;

    if (q->count >= K_MAX_THREADS)
        return;
    if (pos < 0)
        pos = 0;
    if (pos > q->count)
        pos = q->count;
    for (i = q->count; i > pos; i--)
        q->items[i] = q->items[i - 1];
    q->items[pos] = tid;
    q->count++;
}

static int q_pop_front(struct k_waitq *q)
{
    int i, tid;

    if (q->count <= 0)
        return K_TID_NONE;
    tid = q->items[0];
    for (i = 1; i < q->count; i++)
        q->items[i - 1] = q->items[i];
    q->count--;
    return tid;
}

static int q_contains(const struct k_waitq *q, int tid)
{
    int i;

    for (i = 0; i < q->count; i++)
        if (q->items[i] == tid)
            return 1;
    return 0;
}

/* ---- small helpers ---- */

static int k_tid_ok(int tid)
{
    return tid >= 0 && tid < K_MAX_THREADS;
}

static int k_lock_ok(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && k_locks[h].used;
}

static int k_cond_ok(int h)
{
    return h >= 0 && h < K_MAX_CONDS && k_conds[h].used;
}

static void k_make_ready(int tid)
{
    k_stamp++;
    k_threads[tid].state       = K_READY;
    k_threads[tid].ready_stamp = k_stamp;
}

static int k_pick_ready(void)
{
    int i, best = K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (k_threads[i].state != K_READY)
            continue;
        if (best == K_TID_NONE || k_threads[i].ready_stamp < k_threads[best].ready_stamp)
            best = i;
    }
    return best;
}

/* Give up ownership of a lock; the longest-waiting queued thread, if any,
 * receives ownership directly and becomes READY. */
static void k_unlock_handoff(int h)
{
    k_locks[h].owner = K_TID_NONE;
    if (k_locks[h].waiters.count > 0) {
        int next = q_pop_front(&k_locks[h].waiters);

        k_locks[h].owner = next;
        k_make_ready(next);
    }
}

/* ---- threads ---- */

void k_init(void)
{
    k_reset();
    k_inited = 1;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    k_ensure_init();
    if (fn == 0)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (k_threads[i].state == K_UNUSED || k_threads[i].state == K_EXITED) {
            k_threads[i].fn        = fn;
            k_threads[i].arg       = arg;
            k_threads[i].wait_kind = W_NONE;
            k_threads[i].wait_obj  = K_TID_NONE;
            k_threads[i].wait_lock = K_HANDLE_NONE;
            k_make_ready(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    k_ensure_init();
    if (!k_tid_ok(tid))
        return K_UNUSED;
    return k_threads[tid].state;
}

int k_current(void)
{
    k_ensure_init();
    return k_cur;
}

int k_run(int max_steps)
{
    int executed = 0;

    k_ensure_init();
    if (max_steps < 0)
        return -1;
    while (executed < max_steps) {
        int         cur = k_pick_ready();
        k_thread_fn fn;
        void       *arg;

        if (cur == K_TID_NONE)
            break; /* nothing READY: blocked threads stay blocked */
        fn  = k_threads[cur].fn;
        arg = k_threads[cur].arg;
        k_cur = cur;
        fn(arg);
        if (k_cur == cur && k_threads[cur].state == K_READY)
            k_make_ready(cur); /* returned or yielded: back of the queue */
        k_cur = K_TID_NONE;
        executed++;
    }
    return executed;
}

void k_yield(void)
{
    k_ensure_init();
    if (k_cur != K_TID_NONE && k_threads[k_cur].state == K_READY)
        k_make_ready(k_cur);
}

void k_exit(void)
{
    int i;

    k_ensure_init();
    if (k_cur == K_TID_NONE)
        return; /* outside a step: no effect */
    k_threads[k_cur].state     = K_EXITED;
    k_threads[k_cur].wait_kind = W_NONE;
    k_threads[k_cur].wait_obj  = K_TID_NONE;
    k_threads[k_cur].wait_lock = K_HANDLE_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (k_threads[i].state == K_BLOCKED &&
            k_threads[i].wait_kind == W_JOIN &&
            k_threads[i].wait_obj == k_cur)
            k_make_ready(i); /* their k_join completes on retry */
    }
}

int k_join(int tid)
{
    int me;

    k_ensure_init();
    if (!k_tid_ok(tid) || k_threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (k_cur == K_TID_NONE) {
        /* no caller: only an already-completed join can return */
        return k_threads[tid].state == K_EXITED ? 0 : K_PENDING;
    }
    if (tid == k_cur)
        return -K_EINVAL;
    me = k_cur;

    if (k_threads[tid].state == K_EXITED)
        return 0;
    if (k_threads[me].wait_kind != W_JOIN || k_threads[me].wait_obj != tid) {
        k_threads[me].wait_kind = W_JOIN;
        k_threads[me].wait_obj  = tid;
        k_threads[me].wait_lock = K_HANDLE_NONE;
    }
    k_threads[me].state = K_BLOCKED;
    return K_PENDING;
}

/* ---- locks ---- */

int k_lock_create(void)
{
    int i;

    k_ensure_init();
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!k_locks[i].used) {
            k_locks[i].used          = 1;
            k_locks[i].owner         = K_TID_NONE;
            k_locks[i].waiters.count = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int me;

    k_ensure_init();
    if (!k_lock_ok(lock))
        return -K_EINVAL;
    if (k_cur == K_TID_NONE)
        return -K_EINVAL;
    me = k_cur;

    if (k_locks[lock].owner == me)
        return 0; /* already ours: nothing to do */
    if (k_locks[lock].owner != K_TID_NONE) {
        if (!q_contains(&k_locks[lock].waiters, me)) {
            q_push_back(&k_locks[lock].waiters, me);
            /* keep W_COND bookkeeping intact: a signalled waiter that is
             * already queued for the lock must stay recognisable */
            if (k_threads[me].wait_kind != W_COND) {
                k_threads[me].wait_kind = W_LOCK;
                k_threads[me].wait_obj  = lock;
                k_threads[me].wait_lock = K_HANDLE_NONE;
            }
        }
        k_threads[me].state = K_BLOCKED;
        return K_PENDING;
    }
    k_locks[lock].owner = me;
    return 0;
}

int k_lock_release(int lock)
{
    k_ensure_init();
    if (!k_lock_ok(lock))
        return -K_EINVAL;
    if (k_cur == K_TID_NONE || k_locks[lock].owner != k_cur)
        return -K_EPERM;
    k_unlock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    k_ensure_init();
    if (!k_lock_ok(lock))
        return -K_EINVAL;
    if (k_locks[lock].owner != K_TID_NONE || k_locks[lock].waiters.count > 0)
        return -K_EBUSY;
    k_locks[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    k_ensure_init();
    if (!k_lock_ok(lock))
        return K_TID_NONE;
    return k_locks[lock].owner;
}

/* ---- condition variables ---- */

int k_cond_create(void)
{
    int i;

    k_ensure_init();
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!k_conds[i].used) {
            k_conds[i].used          = 1;
            k_conds[i].waiters.count = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int me;

    k_ensure_init();
    if (!k_cond_ok(cond) || !k_lock_ok(lock))
        return -K_EINVAL;
    if (k_cur == K_TID_NONE)
        return -K_EINVAL;
    me = k_cur;

    if (k_threads[me].wait_kind == W_COND &&
        k_threads[me].wait_obj == cond &&
        k_threads[me].wait_lock == lock) {
        /* retried call: done once the lock came back to us */
        if (k_locks[lock].owner == me) {
            k_threads[me].wait_kind = W_NONE;
            k_threads[me].wait_obj  = K_TID_NONE;
            k_threads[me].wait_lock = K_HANDLE_NONE;
            return 0;
        }
        k_threads[me].state = K_BLOCKED;
        return K_PENDING;
    }

    if (k_locks[lock].owner != me)
        return -K_EINVAL; /* must be called by the owner of the lock */

    k_unlock_handoff(lock); /* release; a queued waiter may take over */

    if (!q_contains(&k_conds[cond].waiters, me))
        q_push_back(&k_conds[cond].waiters, me);
    k_threads[me].wait_kind = W_COND;
    k_threads[me].wait_obj  = cond;
    k_threads[me].wait_lock = lock;
    k_threads[me].state     = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int w, lh;

    k_ensure_init();
    if (!k_cond_ok(cond))
        return -K_EINVAL;
    if (k_conds[cond].waiters.count == 0)
        return 0; /* no waiter: nothing to do */

    w = q_pop_front(&k_conds[cond].waiters); /* longest-waiting waiter */
    lh = k_threads[w].wait_lock;
    if (k_lock_ok(lh) && !q_contains(&k_locks[lh].waiters, w)) {
        if (k_locks[lh].owner == K_TID_NONE)
            k_locks[lh].owner = w; /* lock is free: hand it over now */
        else
            q_push_front(&k_locks[lh].waiters, w); /* front: cannot be overtaken */
    }
    k_make_ready(w);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int inserted[K_MAX_LOCKS];
    int i;

    k_ensure_init();
    if (!k_cond_ok(cond))
        return -K_EINVAL;
    for (i = 0; i < K_MAX_LOCKS; i++)
        inserted[i] = 0;
    while (k_conds[cond].waiters.count > 0) {
        int w  = q_pop_front(&k_conds[cond].waiters);
        int lh = k_threads[w].wait_lock;

        if (k_lock_ok(lh) && !q_contains(&k_locks[lh].waiters, w)) {
            if (k_locks[lh].owner == K_TID_NONE &&
                k_locks[lh].waiters.count == 0 && inserted[lh] == 0) {
                k_locks[lh].owner = w; /* free lock: first waiter takes it */
            } else if (k_locks[lh].waiters.count < K_MAX_THREADS) {
                /* keep FIFO order at the front of the lock's queue */
                q_insert_at(&k_locks[lh].waiters, inserted[lh], w);
                inserted[lh]++;
            }
        }
        k_make_ready(w);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    k_ensure_init();
    if (!k_cond_ok(cond))
        return -K_EINVAL;
    if (k_conds[cond].waiters.count > 0)
        return -K_EBUSY;
    k_conds[cond].used = 0;
    return 0;
}
