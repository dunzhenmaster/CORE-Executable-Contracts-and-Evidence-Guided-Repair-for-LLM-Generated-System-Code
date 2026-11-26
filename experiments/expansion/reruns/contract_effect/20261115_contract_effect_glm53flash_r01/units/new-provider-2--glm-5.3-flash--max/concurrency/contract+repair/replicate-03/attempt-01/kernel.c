/*
 * kernel.c — deterministic cooperative kernel (T4).
 *
 * Implements every rule and guarantee of contract.md on top of the
 * declarations in kernel.h:
 *   - one step invokes one READY thread once (§1);
 *   - FIFO by readiness time, ties to the lower tid; BLOCKED/EXITED threads
 *     are never invoked (§2);
 *   - locks: FIFO wait queue, release hands ownership straight to the queue
 *     head, a merely-READY thread can never overtake a handed-off lock (§5);
 *   - condition variables: wait releases the lock by the §5.3 rules,
 *     signal/broadcast move waiters to the FRONT of their lock's queue, a
 *     waiter stays BLOCKED until it owns the lock again (§6);
 *   - blocking calls return K_PENDING and are retried when the kernel
 *     re-invokes the thread (§4);
 *   - k_exit wakes every joiner in join order (§3);
 *   - step-context rules (§14): acquire/release/cond_wait/join return
 *     -K_EINVAL outside a step; create/destroy/signal/broadcast work anywhere.
 *
 * All bookkeeping lives in the fixed tables below and in module statics:
 * no system allocator, no threads, no signals, no atomics/barriers.
 */

#include "kernel.h"

/* Why a thread is not currently runnable. */
enum {
    BK_NONE = 0,      /* plain READY (or being invoked)                     */
    BK_LOCK,          /* sitting in a lock's FIFO wait queue                */
    BK_LOCK_GRANT,    /* ownership handed over; acquire retry returns 0     */
    BK_COND,          /* cond wait: in the cond queue, or re-queued on its  */
                      /* lock after a signal/broadcast (still BLOCKED)      */
    BK_COND_GRANT,    /* lock re-acquired after a wake; wait retry returns 0 */
    BK_JOIN           /* blocked in k_join() on target block_obj            */
};

struct kthread {
    k_thread_fn   fn;
    void         *arg;
    int           state;      /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED  */
    unsigned long ready_seq;  /* when the thread last became READY          */
    int           blk;        /* why the thread is not runnable (BK_*)      */
    int           block_obj;  /* lock handle / cond handle / join target    */
    int           wait_lock;  /* lock a cond waiter must re-acquire         */
    unsigned long join_seq;   /* order in which joiners entered k_join      */
    int           qnext;      /* next thread in a lock/cond wait queue      */
};

static struct kthread th[K_MAX_THREADS];

struct klock {
    int used;                 /* slot allocated by k_lock_create            */
    int owner;                /* owning tid, or K_TID_NONE                  */
    int head;                 /* FIFO wait queue: longest waiter first      */
    int tail;                 /* -1 when the queue is empty                 */
};

struct kcond {
    int used;                 /* slot allocated by k_cond_create            */
    int head;                 /* FIFO wait queue: longest waiter first      */
    int tail;                 /* -1 when the queue is empty                 */
};

static struct klock lk[K_MAX_LOCKS];
static struct kcond cd[K_MAX_CONDS];

static int           cur_tid = K_TID_NONE;  /* thread being invoked, if any */
static unsigned long g_seq   = 0;           /* monotonic FIFO time          */

/* ------------------------------------------------------------------ */
/* Internal helpers                                                    */
/* ------------------------------------------------------------------ */

static int valid_lock(int l)
{
    return l >= 0 && l < K_MAX_LOCKS && lk[l].used;
}

static int valid_cond(int c)
{
    return c >= 0 && c < K_MAX_CONDS && cd[c].used;
}

static int lockq_empty(int l)
{
    return lk[l].head < 0;
}

static int condq_empty(int c)
{
    return cd[c].head < 0;
}

static void make_ready(int t)
{
    th[t].state = K_READY;
    th[t].ready_seq = ++g_seq;
}

static void lockq_push_back(int l, int t)
{
    th[t].qnext = -1;
    if (lk[l].tail < 0)
        lk[l].head = t;
    else
        th[lk[l].tail].qnext = t;
    lk[l].tail = t;
}

static void lockq_push_front(int l, int t)
{
    th[t].qnext = lk[l].head;
    lk[l].head = t;
    if (lk[l].tail < 0)
        lk[l].tail = t;
}

static int lockq_pop_front(int l)
{
    int t = lk[l].head;

    lk[l].head = th[t].qnext;
    if (lk[l].head < 0)
        lk[l].tail = -1;
    th[t].qnext = -1;
    return t;
}

static int lockq_contains(int l, int t)
{
    int x;

    for (x = lk[l].head; x >= 0; x = th[x].qnext)
        if (x == t)
            return 1;
    return 0;
}

static void condq_push_back(int c, int t)
{
    th[t].qnext = -1;
    if (cd[c].tail < 0)
        cd[c].head = t;
    else
        th[cd[c].tail].qnext = t;
    cd[c].tail = t;
}

static int condq_pop_front(int c)
{
    int t = cd[c].head;

    cd[c].head = th[t].qnext;
    if (cd[c].head < 0)
        cd[c].tail = -1;
    th[t].qnext = -1;
    return t;
}

/* A lock can only be taken outright when nobody owns it AND nobody is
 * already queued/granted for it (§5.4: no overtaking). */
static int lock_is_idle(int l)
{
    return lk[l].owner == K_TID_NONE && lockq_empty(l);
}

/* Hand lock ownership to thread w, which is waiting for it (blk is
 * BK_LOCK or BK_COND).  The woken thread keeps K_BLOCKED semantics via
 * the *_GRANT marker: it turns READY now, and its retry returns 0. */
static void grant_lock_to(int l, int w)
{
    lk[l].owner = w;
    th[w].blk = (th[w].blk == BK_LOCK) ? BK_LOCK_GRANT : BK_COND_GRANT;
    make_ready(w);
}

/* Caller owns `l`: release it, handing ownership straight to the queue
 * head if one exists (§5.3). */
static void lock_release_internal(int l)
{
    if (!lockq_empty(l)) {
        grant_lock_to(l, lockq_pop_front(l));
    } else {
        lk[l].owner = K_TID_NONE;
    }
}

/* ------------------------------------------------------------------ */
/* Threads                                                             */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        th[i].fn = NULL;
        th[i].arg = NULL;
        th[i].state = K_UNUSED;
        th[i].ready_seq = 0;
        th[i].blk = BK_NONE;
        th[i].block_obj = -1;
        th[i].wait_lock = K_HANDLE_NONE;
        th[i].join_seq = 0;
        th[i].qnext = -1;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        lk[i].used = 0;
        lk[i].owner = K_TID_NONE;
        lk[i].head = -1;
        lk[i].tail = -1;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        cd[i].used = 0;
        cd[i].head = -1;
        cd[i].tail = -1;
    }
    cur_tid = K_TID_NONE;
    g_seq = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == NULL)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (th[i].state == K_UNUSED || th[i].state == K_EXITED) {
            th[i].fn = fn;
            th[i].arg = arg;
            th[i].blk = BK_NONE;
            th[i].block_obj = -1;
            th[i].wait_lock = K_HANDLE_NONE;
            th[i].join_seq = 0;
            th[i].qnext = -1;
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
    return th[tid].state;
}

int k_current(void)
{
    return cur_tid;
}

int k_run(int max_steps)
{
    int executed = 0;

    if (max_steps < 0)
        return -1;
    while (executed < max_steps) {
        int t = -1;
        int i;

        /* longest-READY thread runs next; scan in ascending tid so equal
         * ages resolve to the lower tid (§2) */
        for (i = 0; i < K_MAX_THREADS; i++) {
            if (th[i].state == K_READY &&
                (t < 0 || th[i].ready_seq < th[t].ready_seq))
                t = i;
        }
        if (t < 0)
            break;              /* nothing READY: blocked threads can only */
        cur_tid = t;            /* be unblocked by READY ones (§1)         */
        th[t].fn(th[t].arg);
        cur_tid = K_TID_NONE;
        executed++;
        if (th[t].state == K_READY)     /* returned (or yielded) and did   */
            th[t].ready_seq = ++g_seq;  /* not block/exit: back of queue   */
    }
    return executed;
}

void k_yield(void)
{
    if (cur_tid < 0)
        return;                         /* no effect outside a step (§2)  */
    th[cur_tid].ready_seq = ++g_seq;    /* to the back right away (§2)    */
}

void k_exit(void)
{
    int me = cur_tid;
    int woke = 0;

    if (me < 0)
        return;                         /* no effect outside a step (§2)  */
    th[me].state = K_EXITED;
    /* Wake every joiner, in the order the joiners entered k_join (§3). */
    while (woke < K_MAX_THREADS) {
        int best = -1;
        int i;

        for (i = 0; i < K_MAX_THREADS; i++) {
            if (th[i].state == K_BLOCKED && th[i].blk == BK_JOIN &&
                th[i].block_obj == me &&
                (best < 0 || th[i].join_seq < th[best].join_seq))
                best = i;
        }
        if (best < 0)
            break;
        th[best].blk = BK_NONE;         /* retry of k_join returns 0      */
        th[best].block_obj = -1;
        th[best].join_seq = 0;
        make_ready(best);
        woke++;
    }
}

int k_join(int tid)
{
    if (cur_tid < 0)
        return -K_EINVAL;               /* needs step context, even for an
                                         * exited target (§14)            */
    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;
    if (th[tid].state == K_UNUSED)
        return -K_EINVAL;               /* unknown tid (§3)               */
    if (tid == cur_tid)
        return -K_EINVAL;
    if (th[tid].state == K_EXITED)
        return 0;                       /* already gone (§3)              */
    th[cur_tid].state = K_BLOCKED;
    th[cur_tid].blk = BK_JOIN;
    th[cur_tid].block_obj = tid;
    th[cur_tid].join_seq = ++g_seq;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* Locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!lk[i].used) {
            lk[i].used = 1;
            lk[i].owner = K_TID_NONE;
            lk[i].head = -1;
            lk[i].tail = -1;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int me;

    if (cur_tid < 0)
        return -K_EINVAL;               /* needs step context (§14)       */
    if (!valid_lock(lock))
        return -K_EINVAL;
    me = cur_tid;
    if (th[me].blk == BK_LOCK_GRANT && th[me].block_obj == lock) {
        th[me].blk = BK_NONE;           /* ownership was handed over; the */
        th[me].block_obj = -1;          /* retry completes (§5.3)         */
        return 0;
    }
    if (lk[lock].owner == me)
        return 0;   /* caller already owns this lock (e.g. it holds it
                     * through a pending BK_COND_GRANT wake, or re-issued
                     * the acquire): succeed without disturbing state, so
                     * the woken thread's retried sequence can proceed to
                     * consume its pending grant on the next call (§4).   */
    if (th[me].blk != BK_NONE)
        return K_PENDING;               /* defensive: stay blocked        */
    if (lock_is_idle(lock)) {
        lk[lock].owner = me;            /* free lock: take it now (§5.2)  */
        return 0;
    }
    if (lockq_contains(lock, me))
        return K_PENDING;               /* never enqueue twice (§5.2)     */
    lockq_push_back(lock, me);          /* held by someone else: FIFO     */
    th[me].blk = BK_LOCK;               /* wait queue (§5.2)              */
    th[me].block_obj = lock;
    th[me].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (cur_tid < 0)
        return -K_EINVAL;               /* needs step context (§14)       */
    if (!valid_lock(lock))
        return -K_EINVAL;
    if (lk[lock].owner != cur_tid)
        return -K_EPERM;                /* not the owner: state unchanged */
    lock_release_internal(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!valid_lock(lock))
        return -K_EINVAL;
    if (lk[lock].owner != K_TID_NONE || !lockq_empty(lock))
        return -K_EBUSY;                /* owned or waited on (§5.6)      */
    lk[lock].used = 0;
    lk[lock].owner = K_TID_NONE;
    lk[lock].head = -1;
    lk[lock].tail = -1;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!valid_lock(lock))
        return K_TID_NONE;
    return lk[lock].owner;
}

/* ------------------------------------------------------------------ */
/* Condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!cd[i].used) {
            cd[i].used = 1;
            cd[i].head = -1;
            cd[i].tail = -1;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int me;

    if (cur_tid < 0)
        return -K_EINVAL;               /* needs step context (§14)       */
    if (!valid_cond(cond) || !valid_lock(lock))
        return -K_EINVAL;
    me = cur_tid;
    if (th[me].blk == BK_COND_GRANT && th[me].wait_lock == lock) {
        /* A signal/broadcast handed this thread the lock while its wait
         * was pending (§6.10/§6.11). The grant is keyed on the lock the
         * wait was entered with, not on which blocked call the thread
         * re-issues first: the woken thread may re-run its whole body
         * and come back through k_lock_acquire (which now succeeds
         * because it owns the lock) before re-issuing the wait. The
         * re-issued wait returns 0 only once it actually holds the
         * lock, so the wake cannot be lost (§6.12). */
        if (lk[lock].owner != me)
            return K_PENDING;           /* wake granted but not ours yet */
        th[me].blk = BK_NONE;           /* woken and holding the lock:    */
        th[me].block_obj = -1;          /* the wait completes (§6.9)      */
        th[me].wait_lock = K_HANDLE_NONE;
        return 0;
    }
    if (th[me].blk != BK_NONE) {
        th[me].state = K_BLOCKED;       /* defensive: stay blocked        */
        return K_PENDING;
    }
    if (lk[lock].owner != me)
        return -K_EINVAL;               /* caller must own the lock (§6.9) */
    /* First wait: join the cond's FIFO queue, then release the lock by
     * the §5.3 handoff rules, then block (§6.9). */
    condq_push_back(cond, me);
    th[me].blk = BK_COND;
    th[me].block_obj = cond;
    th[me].wait_lock = lock;
    lock_release_internal(lock);
    th[me].state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int w;
    int l;

    if (!valid_cond(cond))
        return -K_EINVAL;
    if (condq_empty(cond))
        return 0;                       /* no waiter: no-op, not remembered */
    w = condq_pop_front(cond);          /* longest-waiting waiter (§6.10)   */
    l = th[w].wait_lock;
    if (valid_lock(l) && lock_is_idle(l)) {
        grant_lock_to(l, w);            /* free lock: it owns it at once    */
    } else if (valid_lock(l)) {
        lockq_push_front(l, w);         /* front of the lock's queue; stays */
    } else {                            /* BLOCKED until it owns the lock   */
        th[w].blk = BK_NONE;
        th[w].wait_lock = K_HANDLE_NONE;
        make_ready(w);
    }
    return 0;
}

int k_cond_broadcast(int cond)
{
    int arr[K_MAX_THREADS];
    int granted[K_MAX_LOCKS];
    int n = 0;
    int i;
    int l;

    if (!valid_cond(cond))
        return -K_EINVAL;
    if (condq_empty(cond))
        return 0;                       /* no waiter: no-op (§6.11)       */
    /* Detach the whole FIFO queue. */
    while (!condq_empty(cond) && n < K_MAX_THREADS)
        arr[n++] = condq_pop_front(cond);
    for (i = 0; i < K_MAX_LOCKS; i++)
        granted[i] = 0;
    /* On a free lock only the queue head takes ownership at once (§6.11). */
    for (i = 0; i < n; i++) {
        l = th[arr[i]].wait_lock;
        if (valid_lock(l) && !granted[l] && lock_is_idle(l)) {
            granted[l] = 1;
            grant_lock_to(l, arr[i]);
            arr[i] = -1;
        }
    }
    /* Everyone else moves to the FRONT of its lock's queue, keeping the
     * FIFO relative order: push in reverse so the oldest ends up first. */
    for (i = n - 1; i >= 0; i--) {
        if (arr[i] < 0)
            continue;
        l = th[arr[i]].wait_lock;
        if (valid_lock(l)) {
            lockq_push_front(l, arr[i]);
        } else {
            th[arr[i]].blk = BK_NONE;
            th[arr[i]].wait_lock = K_HANDLE_NONE;
            make_ready(arr[i]);
        }
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!valid_cond(cond))
        return -K_EINVAL;
    if (!condq_empty(cond))
        return -K_EBUSY;                /* waiters queued (§6.8)          */
    cd[cond].used = 0;
    cd[cond].head = -1;
    cd[cond].tail = -1;
    return 0;
}
