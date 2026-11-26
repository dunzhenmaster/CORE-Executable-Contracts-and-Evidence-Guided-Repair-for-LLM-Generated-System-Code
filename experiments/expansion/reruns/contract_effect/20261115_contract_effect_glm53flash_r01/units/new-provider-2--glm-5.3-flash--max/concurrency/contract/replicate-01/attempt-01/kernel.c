/*
 * kernel.c — deterministic cooperative kernel (authoritative spec: contract.md).
 *
 * No system allocator, no real threads, no signals, no atomics: every piece of
 * bookkeeping lives in the fixed tables below or in this module's statics.
 *
 * A "step" invokes one READY thread's function once. Blocking calls
 * (k_lock_acquire / k_cond_wait / k_join) mark the caller BLOCKED and return
 * K_PENDING; the kernel re-invokes the thread later and the call is retried
 * (then it either completes with 0 or blocks again).
 *
 * Lock handoff (contract §5.3/§5.4): releasing hands ownership straight to the
 * head waiter, which becomes READY at once; until that waiter's retried acquire
 * confirms, the lock counts as owned, so a merely-READY thread cannot overtake.
 *
 * Condition variables (contract §6.9–§6.12): k_cond_wait queues the caller on
 * the cond's FIFO and releases the lock with the same handoff rule. Signal
 * moves the longest-waiting waiter to the FRONT of its lock's queue — it stays
 * BLOCKED until it owns the lock, unless the lock was free, in which case it
 * takes ownership immediately and becomes READY. Broadcast does the same for
 * every waiter in FIFO order, preserving their relative order; if the lock is
 * free only the head takes it.
 */

#include "kernel.h"

/* Kind of pending blocking operation recorded for a non-running thread. */
#define BLK_NONE 0
#define BLK_LOCK 1 /* obj = lock handle: queued on that lock's FIFO           */
#define BLK_COND 2 /* obj = cond handle, wlock = lock to re-own before return */
#define BLK_JOIN 3 /* obj = tid being joined                                  */

struct kthread {
    k_thread_fn fn;
    void *arg;
    int state;
    unsigned long seq;    /* when the thread last became READY (FIFO age)   */
    int blk;              /* BLK_* pending blocking operation                */
    int obj;              /* lock handle / cond handle / join target tid     */
    int wlock;            /* BLK_COND: lock to re-acquire                    */
    unsigned long blkseq; /* when the thread blocked (join wake order)       */
};

struct klock {
    int used;
    int owner;  /* owning tid or K_TID_NONE (includes unconfirmed handoff) */
    int handed; /* 1 while ownership is reserved for a not-yet-retried one  */
    int q[K_MAX_THREADS]; /* FIFO waiters, q[0] waits longest              */
    int qlen;
};

struct kcond {
    int used;
    int q[K_MAX_THREADS]; /* FIFO waiters, q[0] waits longest               */
    int qlen;
};

static struct kthread kt_thread[K_MAX_THREADS];
static struct klock kt_lock[K_MAX_LOCKS];
static struct kcond kt_cond[K_MAX_CONDS];
static unsigned long kt_seq;    /* monotonic event counter                */
static int kt_cur = K_TID_NONE; /* tid being invoked; K_TID_NONE outside  */

/* ---------- small FIFO queue helpers ----------
 * Invariants: a thread appears in at most one queue (contract §5.7/§6.12) and
 * never in the queue of a lock it owns, so every queue fits K_MAX_THREADS. */

static int q_contains(const int *q, int qlen, int tid)
{
    for (int i = 0; i < qlen; i++)
        if (q[i] == tid)
            return 1;
    return 0;
}

static void q_push(int *q, int *qlen, int tid)
{
    q[(*qlen)++] = tid;
}

static int q_pop(int *q, int *qlen)
{
    int tid = q[0];
    for (int i = 1; i < *qlen; i++)
        q[i - 1] = q[i];
    (*qlen)--;
    return tid;
}

/* Put tids[0..n-1] (in that order) at the head of the queue. */
static void q_prepend(int *q, int *qlen, const int *tids, int n)
{
    for (int i = *qlen - 1; i >= 0; i--)
        q[i + n] = q[i];
    for (int i = 0; i < n; i++)
        q[i] = tids[i];
    *qlen += n;
}

/* ---------- object helpers ---------- */

static int lock_valid(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && kt_lock[h].used;
}

static int cond_valid(int h)
{
    return h >= 0 && h < K_MAX_CONDS && kt_cond[h].used;
}

/* Free = not owned and nothing handed off to a waiter (contract §5.4). */
static int lock_is_free(const struct klock *l)
{
    return l->owner == K_TID_NONE && l->handed == 0;
}

static void thread_make_ready(int tid)
{
    kt_thread[tid].state = K_READY;
    kt_thread[tid].seq = ++kt_seq;
}

/*
 * Give the lock to waiter w (§5.3 release handoff, §6.10 free-lock signal):
 * w owns it from now on and becomes READY, but keeps its blocked record until
 * its retried acquire/cond_wait confirms. Until then the lock is not free, so
 * no merely-READY thread can take it (§5.4).
 */
static void lock_grant_to(int w, struct klock *l)
{
    l->owner = w;
    l->handed = 1;
    thread_make_ready(w);
}

/* Release a lock owned by the caller: hand it to the head waiter, else free. */
static void lock_release_owned(struct klock *l)
{
    if (l->qlen > 0) {
        int w = q_pop(l->q, &l->qlen);
        lock_grant_to(w, l);
    } else {
        l->owner = K_TID_NONE;
        l->handed = 0;
    }
}

/*
 * A cond waiter has been signalled (§6.10): if its lock is free it takes
 * ownership immediately and becomes READY; otherwise it goes to the FRONT of
 * the lock's wait queue and stays BLOCKED until the lock is handed to it.
 */
static void cond_waiter_wake(int w)
{
    struct kthread *t = &kt_thread[w];
    struct klock *l = NULL;

    if (t->blk == BLK_COND && lock_valid(t->wlock))
        l = &kt_lock[t->wlock];

    if (l == NULL) {
        /* Its lock vanished (destroyed while queued): just unblock. */
        thread_make_ready(w);
        return;
    }
    if (lock_is_free(l)) {
        lock_grant_to(w, l);
    } else {
        int one[1];
        one[0] = w;
        if (!q_contains(l->q, l->qlen, w))
            q_prepend(l->q, &l->qlen, one, 1);
    }
}

/* ---------- threads (contract §1–§4, §14) ---------- */

void k_init(void)
{
    for (int i = 0; i < K_MAX_THREADS; i++) {
        struct kthread *t = &kt_thread[i];
        t->fn = NULL;
        t->arg = NULL;
        t->state = K_UNUSED;
        t->seq = 0;
        t->blk = BLK_NONE;
        t->obj = K_TID_NONE;
        t->wlock = K_HANDLE_NONE;
        t->blkseq = 0;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        struct klock *l = &kt_lock[i];
        l->used = 0;
        l->owner = K_TID_NONE;
        l->handed = 0;
        l->qlen = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        struct kcond *c = &kt_cond[i];
        c->used = 0;
        c->qlen = 0;
    }
    kt_seq = 0;
    kt_cur = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    if (fn == NULL)
        return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        struct kthread *t = &kt_thread[i];
        /* Exited slots are reusable by later spawns (contract §1). */
        if (t->state == K_UNUSED || t->state == K_EXITED) {
            t->fn = fn;
            t->arg = arg;
            t->state = K_READY;
            t->seq = ++kt_seq;
            t->blk = BLK_NONE;
            t->obj = K_TID_NONE;
            t->wlock = K_HANDLE_NONE;
            t->blkseq = 0;
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return kt_thread[tid].state;
}

int k_current(void)
{
    return kt_cur;
}

int k_run(int max_steps)
{
    if (max_steps < 0)
        return -1;
    int done = 0;
    while (done < max_steps) {
        /* Longest-READY first (FIFO); ties would break to the lower tid. */
        int best = K_TID_NONE;
        for (int i = 0; i < K_MAX_THREADS; i++) {
            if (kt_thread[i].state != K_READY)
                continue;
            if (best == K_TID_NONE || kt_thread[i].seq < kt_thread[best].seq)
                best = i;
        }
        if (best == K_TID_NONE)
            break; /* blocked threads can only be woken by READY ones */
        kt_cur = best;
        kt_thread[best].fn(kt_thread[best].arg);
        kt_cur = K_TID_NONE;
        if (kt_thread[best].state == K_READY)
            kt_thread[best].seq = ++kt_seq; /* back of the READY queue */
        done++;
    }
    return done;
}

void k_yield(void)
{
    if (kt_cur == K_TID_NONE)
        return; /* outside a step: no effect (contract §2) */
    kt_thread[kt_cur].seq = ++kt_seq; /* stays READY, back of the queue */
}

void k_exit(void)
{
    if (kt_cur == K_TID_NONE)
        return; /* outside a step: no effect (contract §2) */

    int me = kt_cur;
    kt_thread[me].state = K_EXITED;
    kt_thread[me].blk = BLK_NONE;

    /* Wake every joiner, in the order they entered k_join (contract §3). */
    int joiners[K_MAX_THREADS];
    int nj = 0;
    for (int i = 0; i < K_MAX_THREADS; i++)
        if (kt_thread[i].blk == BLK_JOIN && kt_thread[i].obj == me)
            joiners[nj++] = i;
    for (int i = 1; i < nj; i++) { /* insertion sort by blkseq */
        int x = joiners[i];
        unsigned long xs = kt_thread[x].blkseq;
        int j = i - 1;
        for (; j >= 0 && kt_thread[joiners[j]].blkseq > xs; j--)
            joiners[j + 1] = joiners[j];
        joiners[j + 1] = x;
    }
    for (int i = 0; i < nj; i++) {
        int w = joiners[i];
        kt_thread[w].blk = BLK_NONE;
        thread_make_ready(w);
    }
}

int k_join(int tid)
{
    if (kt_cur == K_TID_NONE)
        return -K_EINVAL; /* §14: needs step context, even on an exited target */
    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;
    if (tid == kt_cur)
        return -K_EINVAL;
    struct kthread *t = &kt_thread[tid];
    if (t->state == K_UNUSED)
        return -K_EINVAL;
    if (t->state == K_EXITED)
        return 0; /* already exited: completes immediately */
    struct kthread *me = &kt_thread[kt_cur];
    me->blk = BLK_JOIN;
    me->obj = tid;
    me->wlock = K_HANDLE_NONE;
    me->blkseq = ++kt_seq;
    me->state = K_BLOCKED;
    return K_PENDING;
}

/* ---------- locks (contract §5, §14) ---------- */

int k_lock_create(void)
{
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        struct klock *l = &kt_lock[i];
        if (!l->used) {
            l->used = 1;
            l->owner = K_TID_NONE;
            l->handed = 0;
            l->qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    if (kt_cur == K_TID_NONE)
        return -K_EINVAL;
    if (!lock_valid(lock))
        return -K_EINVAL;
    struct klock *l = &kt_lock[lock];
    int me = kt_cur;
    struct kthread *t = &kt_thread[me];

    if (l->owner == me) {
        /* Re-entrant acquire, or confirmation of a handoff to us (§5.3). */
        if (t->blk == BLK_LOCK && t->obj == lock)
            t->blk = BLK_NONE;
        l->handed = 0;
        return 0;
    }
    if (lock_is_free(l)) {
        l->owner = me;
        l->handed = 0;
        return 0;
    }
    /* Held or handed to someone else: FIFO queue, no overtaking (§5.2/§5.4). */
    if (!q_contains(l->q, l->qlen, me))
        q_push(l->q, &l->qlen, me);
    t->blk = BLK_LOCK;
    t->obj = lock;
    t->wlock = K_HANDLE_NONE;
    t->blkseq = ++kt_seq;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (kt_cur == K_TID_NONE)
        return -K_EINVAL;
    if (!lock_valid(lock))
        return -K_EINVAL;
    struct klock *l = &kt_lock[lock];
    if (l->owner != kt_cur)
        return -K_EPERM; /* not the owner (released/never held): no change */
    lock_release_owned(l);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    struct klock *l = &kt_lock[lock];
    if (l->owner != K_TID_NONE || l->qlen > 0)
        return -K_EBUSY; /* owned (incl. handed-off) or queued waiters */
    l->used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return kt_lock[lock].owner;
}

/* ---------- condition variables (contract §6, §14) ---------- */

int k_cond_create(void)
{
    for (int i = 0; i < K_MAX_CONDS; i++) {
        struct kcond *c = &kt_cond[i];
        if (!c->used) {
            c->used = 1;
            c->qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    if (kt_cur == K_TID_NONE)
        return -K_EINVAL;
    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;
    struct kcond *c = &kt_cond[cond];
    struct klock *l = &kt_lock[lock];
    int me = kt_cur;
    struct kthread *t = &kt_thread[me];

    if (l->owner != me)
        return -K_EINVAL; /* caller must own the lock (§6.9) */

    if (t->blk == BLK_COND && t->obj == cond && t->wlock == lock) {
        /* Retry after signal/handoff: we own the lock again (§6.9/§6.10). */
        t->blk = BLK_NONE;
        l->handed = 0;
        return 0;
    }

    /* First wait: cond FIFO queue, then release the lock (§5.3 handoff). */
    if (!q_contains(c->q, c->qlen, me))
        q_push(c->q, &c->qlen, me);
    t->blk = BLK_COND;
    t->obj = cond;
    t->wlock = lock;
    t->blkseq = ++kt_seq;
    t->state = K_BLOCKED;
    lock_release_owned(l);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    struct kcond *c = &kt_cond[cond];
    if (c->qlen == 0)
        return 0; /* no waiter: nothing happens, nothing remembered (§6.10) */
    int w = q_pop(c->q, &c->qlen); /* longest-waiting waiter */
    cond_waiter_wake(w);
    return 0;
}

int k_cond_broadcast(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    struct kcond *c = &kt_cond[cond];
    int n = c->qlen;
    if (n == 0)
        return 0;

    int w[K_MAX_THREADS], lw[K_MAX_THREADS], taken[K_MAX_THREADS];
    for (int i = 0; i < n; i++) {
        w[i] = c->q[i];
        lw[i] = (kt_thread[w[i]].blk == BLK_COND)
                    ? kt_thread[w[i]].wlock
                    : K_HANDLE_NONE;
        taken[i] = 0;
    }
    c->qlen = 0;

    /* Wake all waiters in FIFO order (§6.11), grouped per lock so that the
     * members of each group reach the front of their lock's queue keeping
     * their relative order. */
    for (int i = 0; i < n; i++) {
        int g[K_MAX_THREADS], gn = 0;
        if (taken[i])
            continue;
        for (int j = i; j < n; j++) {
            if (!taken[j] && lw[j] == lw[i]) {
                g[gn++] = w[j];
                taken[j] = 1;
            }
        }
        struct klock *l = lock_valid(lw[i]) ? &kt_lock[lw[i]] : NULL;
        if (l == NULL) {
            for (int k = 0; k < gn; k++) /* its lock vanished: unblock */
                thread_make_ready(g[k]);
        } else if (lock_is_free(l)) {
            lock_grant_to(g[0], l); /* only the head takes a free lock */
            if (gn > 1)
                q_prepend(l->q, &l->qlen, &g[1], gn - 1);
        } else {
            q_prepend(l->q, &l->qlen, g, gn); /* to the front, order kept */
        }
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    struct kcond *c = &kt_cond[cond];
    if (c->qlen > 0)
        return -K_EBUSY;
    c->used = 0;
    return 0;
}
