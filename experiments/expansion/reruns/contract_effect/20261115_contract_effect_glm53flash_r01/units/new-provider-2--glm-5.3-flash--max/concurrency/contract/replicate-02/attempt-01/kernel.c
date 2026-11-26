/*
 * kernel.c — deterministic cooperative kernel (contract.md + kernel.h).
 *
 * Single-file implementation. All bookkeeping lives in fixed tables and
 * file-scope statics: no system allocator, no threads, no signals, no
 * atomics or memory-barrier builtins, no filesystem access.
 *
 * Contract points implemented here (§ numbers refer to contract.md):
 *  - §1  fixed thread table, exited slots reusable, k_run stops when no
 *        thread is READY, max_steps < 0 → -1;
 *  - §2  FIFO by READY-entry time, ties broken by lower tid; a thread that
 *        returns from its function (or yields) goes to the back; k_yield /
 *        k_exit outside a step have no effect;
 *  - §3  k_state maps unknown tids to K_UNUSED; k_current is K_TID_NONE
 *        outside a step; k_exit wakes all joiners in join-entry order;
 *  - §4  blocking protocol: the caller is marked BLOCKED and the call
 *        returns K_PENDING; the thread function is re-invoked later and the
 *        call is retried by the thread itself;
 *  - §5  locks: FIFO wait queue, release hands ownership straight to the
 *        head waiter (so a merely READY thread can never overtake the queue,
 *        §5.4), owner never sits in its own wait queue (§5.7), -K_EPERM for
 *        release by a non-owner, -K_EBUSY destroy rules, reusable handles;
 *  - §6  condition variables: cond_wait requires owning the lock, releases
 *        it per the release rules, and completes only once the waiter owns
 *        the lock again; signal/broadcast move waiters to the front of their
 *        lock's queue; with a free lock only the FIFO-head waiter takes it
 *        immediately (§6.11); signalled waiters are never lost (§6.12);
 *  - §14 step-context rules: acquire/release/cond_wait/join outside a step
 *        return -K_EINVAL (join even on an exited target); create/destroy/
 *        signal/broadcast work anywhere.
 */

#include "kernel.h"

struct kthread {
    int state;                    /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;
    unsigned long long ready_seq; /* stamp of when the thread last became READY */
    int wait_lock;                /* lock handle passed to k_cond_wait, or -1 */
    int pending_cond;             /* cond handle of an unfinished cond_wait, or -1 */
    int join_target;              /* tid this thread is blocked joining, or -1 */
    unsigned long long join_seq;  /* order in which joins were entered */
};

struct klock {
    int used;
    int owner;                    /* tid, or K_TID_NONE */
    int q[K_MAX_THREADS];         /* FIFO wait queue */
    int qn;
};

struct kcond {
    int used;
    int q[K_MAX_THREADS];         /* FIFO wait queue */
    int qn;
};

static struct kthread kt_thread[K_MAX_THREADS];
static struct klock kt_lock[K_MAX_LOCKS];
static struct kcond kt_cond[K_MAX_CONDS];
static int kt_cur = K_TID_NONE;
static unsigned long long kt_seq;      /* READY-entry stamp source */
static unsigned long long kt_join_seq; /* join-entry stamp source */

static int lock_valid(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && kt_lock[h].used;
}

static int cond_valid(int h)
{
    return h >= 0 && h < K_MAX_CONDS && kt_cond[h].used;
}

static int lockq_find(int h, int tid)
{
    for (int i = 0; i < kt_lock[h].qn; i++)
        if (kt_lock[h].q[i] == tid)
            return i;
    return -1;
}

static void lockq_push(int h, int tid)
{
    kt_lock[h].q[kt_lock[h].qn++] = tid;
}

/* Insert at the front of a lock's FIFO queue. */
static void lockq_unshift(int h, int tid)
{
    struct klock *l = &kt_lock[h];
    for (int i = l->qn; i > 0; i--)
        l->q[i] = l->q[i - 1];
    l->q[0] = tid;
    l->qn++;
}

static void lockq_remove_at(int h, int at)
{
    struct klock *l = &kt_lock[h];
    for (int i = at + 1; i < l->qn; i++)
        l->q[i - 1] = l->q[i];
    l->qn--;
}

static int condq_find(int h, int tid)
{
    for (int i = 0; i < kt_cond[h].qn; i++)
        if (kt_cond[h].q[i] == tid)
            return i;
    return -1;
}

static void condq_push(int h, int tid)
{
    kt_cond[h].q[kt_cond[h].qn++] = tid;
}

static void condq_remove_at(int h, int at)
{
    struct kcond *c = &kt_cond[h];
    for (int i = at + 1; i < c->qn; i++)
        c->q[i - 1] = c->q[i];
    c->qn--;
}

static int condq_pop(int h)
{
    int w = kt_cond[h].q[0];
    condq_remove_at(h, 0);
    return w;
}

/* Mark a thread READY as of now (back of the READY order). */
static void thread_ready(int tid)
{
    kt_thread[tid].state = K_READY;
    kt_thread[tid].ready_seq = ++kt_seq;
}

/* Drop a thread from every wait queue it might sit in (defensive; used by
 * k_exit so a dead thread can never be handed a lock later). */
static void detach_from_queues(int tid)
{
    for (int h = 0; h < K_MAX_LOCKS; h++) {
        int at = lockq_find(h, tid);
        if (at >= 0)
            lockq_remove_at(h, at);
    }
    for (int h = 0; h < K_MAX_CONDS; h++) {
        int at = condq_find(h, tid);
        if (at >= 0)
            condq_remove_at(h, at);
    }
}

/* Release lock h; the caller is known to own it. Hands ownership directly to
 * the head waiter if any (§5.3), otherwise leaves the lock free. */
static void lock_release_owned(int h)
{
    struct klock *l = &kt_lock[h];
    if (l->qn > 0) {
        int w = l->q[0];
        lockq_remove_at(h, 0);
        l->owner = w;
        thread_ready(w);
    } else {
        l->owner = K_TID_NONE;
    }
}

/* Waiter w was just popped from its condition queue (§6.10). If its lock is
 * free, it takes ownership at once and becomes READY. Otherwise it stays
 * BLOCKED and the caller must place it at the front of the lock's queue;
 * cond_wake returns 0 exactly in that case. */
static int cond_wake(int w)
{
    int lk = kt_thread[w].wait_lock;
    if (!lock_valid(lk)) {
        /* Degenerate: its lock was destroyed meanwhile. Make the thread READY
         * anyway so the wakeup is not lost (§6.12); the cond_wait retry will
         * complete. */
        thread_ready(w);
        return 1;
    }
    struct klock *l = &kt_lock[lk];
    if (l->owner == K_TID_NONE && l->qn == 0) {
        l->owner = w;
        thread_ready(w);
        return 1;
    }
    return 0;
}

void k_init(void)
{
    for (int i = 0; i < K_MAX_THREADS; i++) {
        kt_thread[i].state = K_UNUSED;
        kt_thread[i].fn = 0;
        kt_thread[i].arg = 0;
        kt_thread[i].ready_seq = 0;
        kt_thread[i].wait_lock = -1;
        kt_thread[i].pending_cond = -1;
        kt_thread[i].join_target = -1;
        kt_thread[i].join_seq = 0;
    }
    for (int h = 0; h < K_MAX_LOCKS; h++) {
        kt_lock[h].used = 0;
        kt_lock[h].owner = K_TID_NONE;
        kt_lock[h].qn = 0;
    }
    for (int h = 0; h < K_MAX_CONDS; h++) {
        kt_cond[h].used = 0;
        kt_cond[h].qn = 0;
    }
    kt_cur = K_TID_NONE;
    kt_seq = 0;
    kt_join_seq = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    if (fn == 0)
        return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        struct kthread *t = &kt_thread[i];
        if (t->state == K_UNUSED || t->state == K_EXITED) {
            t->state = K_READY;
            t->fn = fn;
            t->arg = arg;
            t->wait_lock = -1;
            t->pending_cond = -1;
            t->join_target = -1;
            t->join_seq = 0;
            t->ready_seq = ++kt_seq;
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

/* Longest-READY thread; stamps are unique so the lower tid wins any
 * hypothetical tie by scan order (§2). */
static int pick_ready(void)
{
    int best = -1;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (kt_thread[i].state != K_READY)
            continue;
        if (best < 0 || kt_thread[i].ready_seq < kt_thread[best].ready_seq)
            best = i;
    }
    return best;
}

int k_run(int max_steps)
{
    if (max_steps < 0)
        return -1;
    if (kt_cur != K_TID_NONE)
        return 0; /* a step never drives the kernel itself */
    int done = 0;
    while (done < max_steps) {
        int t = pick_ready();
        if (t < 0)
            break; /* no READY thread: stop (§1) */
        kt_cur = t;
        kt_thread[t].fn(kt_thread[t].arg);
        kt_cur = K_TID_NONE;
        if (kt_thread[t].state == K_READY)
            kt_thread[t].ready_seq = ++kt_seq; /* back of the queue (§2) */
        done++;
    }
    return done;
}

void k_yield(void)
{
    if (kt_cur == K_TID_NONE)
        return; /* no effect outside a step (§2) */
    if (kt_thread[kt_cur].state == K_READY)
        kt_thread[kt_cur].ready_seq = ++kt_seq;
}

void k_exit(void)
{
    if (kt_cur == K_TID_NONE)
        return; /* no effect outside a step (§2) */
    int t = kt_cur;
    detach_from_queues(t);
    kt_thread[t].state = K_EXITED;
    kt_thread[t].wait_lock = -1;
    kt_thread[t].pending_cond = -1;
    kt_thread[t].join_target = -1;
    /* Wake everyone joined on t, in the order they entered join (§3). */
    int js[K_MAX_THREADS];
    int n = 0;
    for (int i = 0; i < K_MAX_THREADS; i++)
        if (kt_thread[i].state == K_BLOCKED && kt_thread[i].join_target == t)
            js[n++] = i;
    for (int a = 1; a < n; a++) { /* insertion sort by join-entry stamp */
        int v = js[a];
        int b = a - 1;
        while (b >= 0 && kt_thread[js[b]].join_seq > kt_thread[v].join_seq) {
            js[b + 1] = js[b];
            b--;
        }
        js[b + 1] = v;
    }
    for (int a = 0; a < n; a++) {
        int w = js[a];
        kt_thread[w].join_target = -1;
        thread_ready(w);
    }
}

int k_join(int tid)
{
    if (kt_cur == K_TID_NONE)
        return -K_EINVAL; /* §14: even on an already exited target */
    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;
    if (tid == kt_cur)
        return -K_EINVAL;
    struct kthread *t = &kt_thread[kt_cur];
    struct kthread *target = &kt_thread[tid];
    if (target->state == K_UNUSED)
        return -K_EINVAL; /* unknown tid */
    if (target->state == K_EXITED)
        return 0; /* already done: immediate success (§3) */
    if (t->state != K_READY)
        return -K_EINVAL; /* cannot enter a second wait */
    t->state = K_BLOCKED;
    t->join_target = tid;
    t->join_seq = ++kt_join_seq;
    return K_PENDING;
}

int k_lock_create(void)
{
    for (int h = 0; h < K_MAX_LOCKS; h++) {
        if (!kt_lock[h].used) {
            kt_lock[h].used = 1;
            kt_lock[h].owner = K_TID_NONE;
            kt_lock[h].qn = 0;
            return h;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (kt_cur == K_TID_NONE)
        return -K_EINVAL; /* §14 */
    struct klock *l = &kt_lock[lock];
    struct kthread *t = &kt_thread[kt_cur];
    if (l->owner == kt_cur)
        return 0; /* already ours: never enqueue the owner (§5.7) */
    if (t->state != K_READY)
        return -K_EINVAL; /* cannot enter a second wait */
    if (l->owner == K_TID_NONE) {
        l->owner = kt_cur;
        return 0;
    }
    if (lockq_find(lock, kt_cur) < 0)
        lockq_push(lock, kt_cur); /* FIFO, never duplicated (§5.2) */
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (kt_cur == K_TID_NONE)
        return -K_EINVAL; /* §14 */
    struct klock *l = &kt_lock[lock];
    if (l->owner != kt_cur)
        return -K_EPERM; /* not the owner (incl. free): state unchanged */
    lock_release_owned(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    struct klock *l = &kt_lock[lock];
    if (l->owner != K_TID_NONE || l->qn > 0)
        return -K_EBUSY; /* §5.6: state unchanged */
    l->used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return kt_lock[lock].owner;
}

int k_cond_create(void)
{
    for (int h = 0; h < K_MAX_CONDS; h++) {
        if (!kt_cond[h].used) {
            kt_cond[h].used = 1;
            kt_cond[h].qn = 0;
            return h;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    if (kt_cur == K_TID_NONE)
        return -K_EINVAL; /* §14 */
    struct kthread *t = &kt_thread[kt_cur];
    if (t->pending_cond >= 0 && t->pending_cond == cond) {
        /* Retry of a wait that was signalled (§6.9): the handoff made us own
         * the lock again, so returning 0 returns with the lock held. If that
         * lock vanished meanwhile we still complete, so the wakeup is not
         * lost (§6.12). */
        if (lock_valid(lock) && kt_lock[lock].owner != kt_cur)
            return -K_EINVAL;
        t->pending_cond = -1;
        t->wait_lock = -1;
        return 0;
    }
    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;
    if (kt_lock[lock].owner != kt_cur)
        return -K_EINVAL; /* caller must hold the lock; state unchanged */
    if (t->state != K_READY)
        return -K_EINVAL; /* cannot enter a second wait */
    if (condq_find(cond, kt_cur) < 0)
        condq_push(cond, kt_cur); /* at most once per cond queue (§6.12) */
    t->wait_lock = lock;
    t->pending_cond = cond;
    lock_release_owned(lock); /* release per §5.3, handing to the head waiter */
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (kt_cond[cond].qn == 0)
        return 0; /* no waiter: not remembered (§6.10) */
    int w = condq_pop(cond);
    if (!cond_wake(w))
        lockq_unshift(kt_thread[w].wait_lock, w); /* front of the lock queue */
    return 0;
}

int k_cond_broadcast(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    struct kcond *c = &kt_cond[cond];
    int n = c->qn;
    if (n == 0)
        return 0;
    int ws[K_MAX_THREADS];
    for (int i = 0; i < n; i++)
        ws[i] = c->q[i];
    c->qn = 0;
    int claimed[K_MAX_LOCKS] = {0};
    int queued[K_MAX_THREADS];
    int qn = 0;
    /* FIFO pass: only the head waiter of a free lock takes it immediately;
     * everyone else stays blocked (§6.11). */
    for (int i = 0; i < n; i++) {
        int w = ws[i];
        int lk = kt_thread[w].wait_lock;
        if (lock_valid(lk) && !claimed[lk] &&
            kt_lock[lk].owner == K_TID_NONE && kt_lock[lk].qn == 0) {
            claimed[lk] = 1;
            kt_lock[lk].owner = w;
            thread_ready(w);
        } else {
            queued[qn++] = w;
        }
    }
    /* The rest go to the front of their lock's queue keeping their relative
     * FIFO order: insert in reverse. A waiter whose lock vanished meanwhile
     * is made READY so the wakeup is not lost (§6.12). */
    for (int i = qn - 1; i >= 0; i--) {
        int w = queued[i];
        int lk = kt_thread[w].wait_lock;
        if (lock_valid(lk))
            lockq_unshift(lk, w);
        else
            thread_ready(w);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (kt_cond[cond].qn > 0)
        return -K_EBUSY; /* §6.8 */
    kt_cond[cond].used = 0;
    return 0;
}
