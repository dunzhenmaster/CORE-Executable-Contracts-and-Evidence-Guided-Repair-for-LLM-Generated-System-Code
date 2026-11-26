#include "kernel.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Internal state                                                      */
/* ------------------------------------------------------------------ */

enum {
    PEND_NONE = 0,
    PEND_LOCK,
    PEND_COND,
    PEND_JOIN
};

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;               /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    unsigned long seq;       /* readiness order; smaller = ready longer  */
    int pend_kind;           /* PEND_*                                   */
    int pend_lock;           /* lock involved in the pending operation    */
    int pend_cond;           /* cond involved in the pending operation    */
    int pend_tid;            /* target of a pending join                  */
    int pend_ready;          /* operation has been satisfied / signalled  */
} kthread_t;

typedef struct {
    int used;
    int owner;
    int waiters[K_MAX_THREADS];
    int nwait;
} klock_t;

typedef struct {
    int used;
    int waiters[K_MAX_THREADS];
    int nwait;
} kcond_t;

static kthread_t g_threads[K_MAX_THREADS];
static klock_t g_locks[K_MAX_LOCKS];
static kcond_t g_conds[K_MAX_CONDS];
static int g_current;
static unsigned long g_seq;

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static int tid_valid(int tid)
{
    return tid >= 0 && tid < K_MAX_THREADS;
}

static int lock_valid(int lock)
{
    return lock >= 0 && lock < K_MAX_LOCKS && g_locks[lock].used;
}

static int cond_valid(int cond)
{
    return cond >= 0 && cond < K_MAX_CONDS && g_conds[cond].used;
}

static void mark_ready(int tid)
{
    g_threads[tid].state = K_READY;
    g_threads[tid].seq = g_seq++;
}

/* Make a blocked thread ready.  A thread that is already ready keeps its
 * readiness age (it is not moved to the back of the queue). */
static void wake_thread(int tid)
{
    if (!tid_valid(tid))
        return;
    if (g_threads[tid].state == K_BLOCKED)
        mark_ready(tid);
}

/* ------------------------------------------------------------------ */
/* Lock wait queue (FIFO array, at most K_MAX_THREADS entries)         */
/* ------------------------------------------------------------------ */

static void lockq_push_back(klock_t *l, int tid)
{
    if (l->nwait < K_MAX_THREADS)
        l->waiters[l->nwait++] = tid;
}

static void lockq_insert_at(klock_t *l, int idx, int tid)
{
    int i;

    if (l->nwait >= K_MAX_THREADS)
        return;
    if (idx < 0)
        idx = 0;
    if (idx > l->nwait)
        idx = l->nwait;
    for (i = l->nwait; i > idx; i--)
        l->waiters[i] = l->waiters[i - 1];
    l->waiters[idx] = tid;
    l->nwait++;
}

static int lockq_pop_front(klock_t *l)
{
    int tid, i;

    if (l->nwait <= 0)
        return K_TID_NONE;
    tid = l->waiters[0];
    for (i = 1; i < l->nwait; i++)
        l->waiters[i - 1] = l->waiters[i];
    l->nwait--;
    return tid;
}

static int lockq_remove(klock_t *l, int tid)
{
    int i, j;

    for (i = 0; i < l->nwait; i++) {
        if (l->waiters[i] == tid) {
            for (j = i + 1; j < l->nwait; j++)
                l->waiters[j - 1] = l->waiters[j];
            l->nwait--;
            return 1;
        }
    }
    return 0;
}

static int lockq_contains(const klock_t *l, int tid)
{
    int i;

    for (i = 0; i < l->nwait; i++)
        if (l->waiters[i] == tid)
            return 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Condition wait queue (FIFO array)                                   */
/* ------------------------------------------------------------------ */

static void condq_push_back(kcond_t *c, int tid)
{
    if (c->nwait < K_MAX_THREADS)
        c->waiters[c->nwait++] = tid;
}

static int condq_pop_front(kcond_t *c)
{
    int tid, i;

    if (c->nwait <= 0)
        return K_TID_NONE;
    tid = c->waiters[0];
    for (i = 1; i < c->nwait; i++)
        c->waiters[i - 1] = c->waiters[i];
    c->nwait--;
    return tid;
}

static int condq_remove(kcond_t *c, int tid)
{
    int i, j;

    for (i = 0; i < c->nwait; i++) {
        if (c->waiters[i] == tid) {
            for (j = i + 1; j < c->nwait; j++)
                c->waiters[j - 1] = c->waiters[j];
            c->nwait--;
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Pending-operation bookkeeping                                       */
/* ------------------------------------------------------------------ */

static void drop_pending(int tid)
{
    kthread_t *t = &g_threads[tid];

    if (t->pend_kind == PEND_LOCK) {
        if (lock_valid(t->pend_lock))
            lockq_remove(&g_locks[t->pend_lock], tid);
    } else if (t->pend_kind == PEND_COND) {
        if (lock_valid(t->pend_lock))
            lockq_remove(&g_locks[t->pend_lock], tid);
        if (cond_valid(t->pend_cond))
            condq_remove(&g_conds[t->pend_cond], tid);
    }
    t->pend_kind = PEND_NONE;
    t->pend_lock = K_HANDLE_NONE;
    t->pend_cond = K_HANDLE_NONE;
    t->pend_tid = K_TID_NONE;
    t->pend_ready = 0;
}

/* ------------------------------------------------------------------ */
/* Ownership transfer                                                  */
/* ------------------------------------------------------------------ */

/* Release ownership held by the caller: hand it directly to the
 * longest-waiting queued thread, if any. */
static void release_ownership(klock_t *l)
{
    if (l->nwait > 0) {
        int w = lockq_pop_front(l);
        l->owner = w;
        wake_thread(w);
    } else {
        l->owner = K_TID_NONE;
    }
}

/* Move one signalled condition waiter into its lock's wait queue.  A
 * waiter whose lock is free receives ownership immediately so it cannot be
 * overtaken by threads that are merely READY.
 *
 * Signalled waiters belong ahead of threads that are merely queued for the
 * lock, but they must keep their own order: a waiter signalled later is
 * inserted behind the ones already moved there by earlier signals (a plain
 * "insert at index 0" would reverse the wakeup order). */
static void signal_one_waiter(int tid)
{
    int lock = g_threads[tid].pend_lock;
    klock_t *l;

    g_threads[tid].pend_ready = 1;
    if (!lock_valid(lock)) {
        wake_thread(tid);
        return;
    }
    l = &g_locks[lock];
    if (l->owner == K_TID_NONE) {
        /* Lock already free: grant it now. */
        l->owner = tid;
    } else {
        int idx = 0;

        while (idx < l->nwait) {
            int w = l->waiters[idx];

            if (!tid_valid(w) ||
                g_threads[w].pend_kind != PEND_COND ||
                !g_threads[w].pend_ready)
                break;
            idx++;
        }
        lockq_insert_at(l, idx, tid);
    }
    wake_thread(tid);
}

/* ------------------------------------------------------------------ */
/* Thread scheduler                                                    */
/* ------------------------------------------------------------------ */

static int pick_ready(void)
{
    unsigned long best_seq = 0;
    int best = K_TID_NONE;
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state != K_READY)
            continue;
        if (best == K_TID_NONE || g_threads[i].seq < best_seq ||
            (g_threads[i].seq == best_seq && i < best)) {
            best = i;
            best_seq = g_threads[i].seq;
        }
    }
    return best;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    int i;

    memset(g_threads, 0, sizeof(g_threads));
    memset(g_locks, 0, sizeof(g_locks));
    memset(g_conds, 0, sizeof(g_conds));

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].state = K_UNUSED;
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_threads[i].seq = 0;
        g_threads[i].pend_kind = PEND_NONE;
        g_threads[i].pend_lock = K_HANDLE_NONE;
        g_threads[i].pend_cond = K_HANDLE_NONE;
        g_threads[i].pend_tid = K_TID_NONE;
        g_threads[i].pend_ready = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].nwait = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].nwait = 0;
    }
    g_current = K_TID_NONE;
    g_seq = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int slot = K_TID_NONE;
    int i;
    kthread_t *t;

    if (fn == NULL)
        return K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_UNUSED ||
            g_threads[i].state == K_EXITED) {
            slot = i;
            break;
        }
    }
    if (slot == K_TID_NONE)
        return K_TID_NONE;

    t = &g_threads[slot];
    t->fn = fn;
    t->arg = arg;
    t->pend_kind = PEND_NONE;
    t->pend_lock = K_HANDLE_NONE;
    t->pend_cond = K_HANDLE_NONE;
    t->pend_tid = K_TID_NONE;
    t->pend_ready = 0;
    t->seq = g_seq++;
    t->state = K_READY;
    return slot;
}

int k_state(int tid)
{
    if (!tid_valid(tid))
        return K_UNUSED;
    return g_threads[tid].state;
}

int k_current(void)
{
    return g_current;
}

int k_run(int max_steps)
{
    int steps = 0;

    if (max_steps < 0)
        return -1;
    if (g_current != K_TID_NONE)
        return 0; /* not re-entrant */

    while (steps < max_steps) {
        int tid = pick_ready();

        if (tid == K_TID_NONE)
            break;

        g_current = tid;
        if (g_threads[tid].fn != NULL)
            g_threads[tid].fn(g_threads[tid].arg);

        /* A thread that simply returns goes to the back of the READY
         * queue.  Blocked/exited threads are not re-queued. */
        if (g_threads[tid].state == K_READY)
            g_threads[tid].seq = g_seq++;

        g_current = K_TID_NONE;
        steps++;
    }

    g_current = K_TID_NONE;
    return steps;
}

void k_yield(void)
{
    int tid = g_current;

    if (tid == K_TID_NONE)
        return;
    if (g_threads[tid].state == K_READY)
        g_threads[tid].seq = g_seq++;
}

void k_exit(void)
{
    int tid = g_current;
    int i;

    if (tid == K_TID_NONE)
        return;

    g_threads[tid].state = K_EXITED;
    drop_pending(tid);

    /* Wake every thread joining this one. */
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (i == tid)
            continue;
        if (g_threads[i].pend_kind == PEND_JOIN &&
            g_threads[i].pend_tid == tid &&
            g_threads[i].state == K_BLOCKED) {
            g_threads[i].pend_ready = 1;
            mark_ready(i);
        }
    }
}

int k_join(int tid)
{
    int self;
    kthread_t *t;
    kthread_t *me;

    if (!tid_valid(tid))
        return -K_EINVAL;

    self = g_current;
    if (self == K_TID_NONE)
        return -K_EINVAL;
    if (tid == self)
        return -K_EINVAL;

    t = &g_threads[tid];
    me = &g_threads[self];

    if (me->pend_kind == PEND_JOIN && me->pend_tid == tid) {
        if (me->pend_ready || t->state == K_EXITED) {
            drop_pending(self);
            return 0;
        }
        if (t->state == K_UNUSED)
            return -K_EINVAL;
        me->state = K_BLOCKED;
        return K_PENDING;
    }

    if (t->state == K_UNUSED)
        return -K_EINVAL;
    if (t->state == K_EXITED) {
        drop_pending(self);
        return 0;
    }

    drop_pending(self);
    me->pend_kind = PEND_JOIN;
    me->pend_tid = tid;
    me->pend_lock = K_HANDLE_NONE;
    me->pend_cond = K_HANDLE_NONE;
    me->pend_ready = 0;
    me->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].nwait = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int self;
    klock_t *l;

    if (!lock_valid(lock))
        return -K_EINVAL;

    self = g_current;
    if (self == K_TID_NONE)
        return -K_EINVAL;

    l = &g_locks[lock];

    /* A thread woken from k_cond_wait() re-enters its function from the top,
     * so it normally retries k_lock_acquire() before retrying k_cond_wait().
     * That acquisition is part of the pending condition wait: keep the
     * PEND_COND bookkeeping so the retried k_cond_wait() can still complete
     * and return 0, and never lose the queue position the signal gave us. */
    if (g_threads[self].pend_kind == PEND_COND &&
        g_threads[self].pend_lock == lock) {
        if (l->owner == self) {
            /* Ownership was already handed to us. */
            return 0;
        }
        if (l->owner == K_TID_NONE) {
            /* Defensive: lock became free while we were queued. */
            l->owner = self;
            return 0;
        }
        if (!lockq_contains(l, self))
            lockq_insert_at(l, 0, self);
        g_threads[self].state = K_BLOCKED;
        return K_PENDING;
    }

    /* Already the owner (either from a fresh acquisition or from a
     * hand-off performed by k_lock_release/k_cond_signal). */
    if (l->owner == self) {
        drop_pending(self);
        return 0;
    }

    if (l->owner == K_TID_NONE) {
        l->owner = self;
        drop_pending(self);
        return 0;
    }

    if (!(g_threads[self].pend_kind == PEND_LOCK &&
          g_threads[self].pend_lock == lock &&
          lockq_contains(l, self))) {
        drop_pending(self);
        lockq_push_back(l, self);
        g_threads[self].pend_kind = PEND_LOCK;
        g_threads[self].pend_lock = lock;
        g_threads[self].pend_cond = K_HANDLE_NONE;
        g_threads[self].pend_tid = K_TID_NONE;
        g_threads[self].pend_ready = 0;
    }

    g_threads[self].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int self;
    klock_t *l;

    if (!lock_valid(lock))
        return -K_EINVAL;

    self = g_current;
    if (self == K_TID_NONE)
        return -K_EINVAL;

    l = &g_locks[lock];
    if (l->owner != self)
        return -K_EPERM;

    release_ownership(l);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_locks[lock].owner != K_TID_NONE || g_locks[lock].nwait > 0)
        return -K_EBUSY;

    g_locks[lock].used = 0;
    g_locks[lock].owner = K_TID_NONE;
    g_locks[lock].nwait = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return g_locks[lock].owner;
}

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].nwait = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int self;
    klock_t *l;
    kcond_t *c;

    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;

    self = g_current;
    if (self == K_TID_NONE)
        return -K_EINVAL;

    l = &g_locks[lock];
    c = &g_conds[cond];

    /* Retry after having been signalled: the lock may already be ours or
     * may still be in the hands of another thread. */
    if (g_threads[self].pend_kind == PEND_COND &&
        g_threads[self].pend_cond == cond &&
        g_threads[self].pend_lock == lock) {
        if (l->owner == self) {
            drop_pending(self);
            return 0;
        }
        if (l->owner == K_TID_NONE) {
            /* Defensive: lock became free while we were queued. */
            l->owner = self;
            lockq_remove(l, self);
            drop_pending(self);
            return 0;
        }
        /* Still waiting for the lock; remain queued and blocked. */
        g_threads[self].state = K_BLOCKED;
        return K_PENDING;
    }

    /* A fresh wait may only be started by the lock owner. */
    if (l->owner != self)
        return -K_EINVAL;

    drop_pending(self);
    condq_push_back(c, self);
    g_threads[self].pend_kind = PEND_COND;
    g_threads[self].pend_lock = lock;
    g_threads[self].pend_cond = cond;
    g_threads[self].pend_tid = K_TID_NONE;
    g_threads[self].pend_ready = 0;
    g_threads[self].state = K_BLOCKED;

    release_ownership(l);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    kcond_t *c;
    int tid;

    if (!cond_valid(cond))
        return -K_EINVAL;

    c = &g_conds[cond];
    if (c->nwait <= 0)
        return 0;

    tid = condq_pop_front(c);
    signal_one_waiter(tid);
    return 0;
}

int k_cond_broadcast(int cond)
{
    kcond_t *c;
    int waiters[K_MAX_THREADS];
    int n;
    int i;

    if (!cond_valid(cond))
        return -K_EINVAL;

    c = &g_conds[cond];
    n = c->nwait;
    for (i = 0; i < n; i++)
        waiters[i] = c->waiters[i];
    c->nwait = 0;

    /* Move every waiter, in FIFO order, ahead of the lock's other waiters. */
    for (i = 0; i < n; i++)
        signal_one_waiter(waiters[i]);

    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (g_conds[cond].nwait > 0)
        return -K_EBUSY;

    g_conds[cond].used = 0;
    g_conds[cond].nwait = 0;
    return 0;
}
