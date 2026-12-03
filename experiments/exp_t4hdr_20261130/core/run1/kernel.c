/*
 * Deterministic cooperative kernel (single translation unit).
 *
 * All bookkeeping lives in fixed static tables.  There is no system
 * allocator, no threading, no signals, no atomics and no I/O.
 *
 * Scheduling: READY threads are held in a FIFO linked list via `next_ready`.
 * A thread that returns from its step, or calls k_yield(), goes to the tail.
 * Blocking calls enqueue the caller on the relevant FIFO queue and return
 * K_PENDING; ownership hand-offs make the waiter READY again directly.
 */

#include "kernel.h"

/* Why a thread is currently blocked. */
enum {
    W_NONE = 0,
    W_LOCK,   /* waiting for a lock in the lock's FIFO queue */
    W_COND,   /* waiting on a condition variable (lock already released) */
    W_JOIN    /* waiting for another thread to exit */
};

/* What a woken thread's retried blocking call must report. */
enum {
    R_NONE = 0,
    R_ACQUIRE, /* k_lock_acquire on resume_lock already owns it */
    R_WAIT,    /* k_cond_wait on resume_cond has re-acquired the lock */
    R_JOIN     /* k_join on resume_tid: the target has exited */
};

typedef struct {
    int state;              /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;
    unsigned gen;           /* bumped on every spawn, detects slot reuse */

    int in_ready;           /* linked into the READY queue */
    int next_ready;         /* READY queue link */

    int wait_kind;
    int wait_lock;
    int wait_cond;
    int wait_target;
    unsigned wait_seq;      /* FIFO order for join waiters */

    int resume_kind;
    int resume_lock;
    int resume_cond;
    int resume_tid;

    int q_next;             /* link in a lock or condition FIFO queue */
} kthread;

typedef struct {
    int used;
    int owner;              /* tid or K_TID_NONE */
    int q_head;
    int q_tail;
} klock;

typedef struct {
    int used;
    int q_head;
    int q_tail;
} kcond;

static kthread g_threads[K_MAX_THREADS];
static klock   g_locks[K_MAX_LOCKS];
static kcond   g_conds[K_MAX_CONDS];

static int      g_current    = K_TID_NONE;
static int      g_ready_head = K_TID_NONE;
static int      g_ready_tail = K_TID_NONE;
static unsigned g_wait_seq   = 0;

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static int in_step(void)
{
    return g_current != K_TID_NONE;
}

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

/* READY queue: FIFO, so the longest-READY thread is always at the head. */
static void ready_push(int tid)
{
    kthread *t;

    if (!tid_valid(tid))
        return;
    t = &g_threads[tid];
    if (t->in_ready)
        return;
    t->in_ready = 1;
    t->next_ready = K_TID_NONE;
    if (g_ready_tail == K_TID_NONE) {
        g_ready_head = tid;
        g_ready_tail = tid;
    } else {
        g_threads[g_ready_tail].next_ready = tid;
        g_ready_tail = tid;
    }
}

static int ready_pop(void)
{
    int tid = g_ready_head;

    if (tid == K_TID_NONE)
        return K_TID_NONE;
    g_ready_head = g_threads[tid].next_ready;
    if (g_ready_head == K_TID_NONE)
        g_ready_tail = K_TID_NONE;
    g_threads[tid].next_ready = K_TID_NONE;
    g_threads[tid].in_ready = 0;
    return tid;
}

/* Lock wait queue. */
static void lock_q_push_back(int lock, int tid)
{
    klock *l = &g_locks[lock];

    g_threads[tid].q_next = K_TID_NONE;
    if (l->q_tail == K_TID_NONE) {
        l->q_head = tid;
        l->q_tail = tid;
    } else {
        g_threads[l->q_tail].q_next = tid;
        l->q_tail = tid;
    }
}

static void lock_q_push_front(int lock, int tid)
{
    klock *l = &g_locks[lock];

    g_threads[tid].q_next = l->q_head;
    l->q_head = tid;
    if (l->q_tail == K_TID_NONE)
        l->q_tail = tid;
}

static int lock_q_pop_head(int lock)
{
    klock *l = &g_locks[lock];
    int tid = l->q_head;

    if (tid == K_TID_NONE)
        return K_TID_NONE;
    l->q_head = g_threads[tid].q_next;
    if (l->q_head == K_TID_NONE)
        l->q_tail = K_TID_NONE;
    g_threads[tid].q_next = K_TID_NONE;
    return tid;
}

/* Condition variable wait queue. */
static void cond_q_push_back(int cond, int tid)
{
    kcond *c = &g_conds[cond];

    g_threads[tid].q_next = K_TID_NONE;
    if (c->q_tail == K_TID_NONE) {
        c->q_head = tid;
        c->q_tail = tid;
    } else {
        g_threads[c->q_tail].q_next = tid;
        c->q_tail = tid;
    }
}

static int cond_q_pop_head(int cond)
{
    kcond *c = &g_conds[cond];
    int tid = c->q_head;

    if (tid == K_TID_NONE)
        return K_TID_NONE;
    c->q_head = g_threads[tid].q_next;
    if (c->q_head == K_TID_NONE)
        c->q_tail = K_TID_NONE;
    g_threads[tid].q_next = K_TID_NONE;
    return tid;
}

/* Hand a lock to `tid`, which was removed from the lock's queue. */
static void grant_lock(int lock, int tid)
{
    kthread *t = &g_threads[tid];

    g_locks[lock].owner = tid;
    if (t->wait_kind == W_COND) {
        t->resume_kind = R_WAIT;
        t->resume_cond = t->wait_cond;
        t->resume_lock = lock;
    } else {
        t->resume_kind = R_ACQUIRE;
        t->resume_lock = lock;
    }
    t->wait_kind = W_NONE;
    t->state = K_READY;
    ready_push(tid);
}

/* Release `lock`; hand ownership straight to the queue head, if any. */
static void release_lock_internal(int lock)
{
    int next;

    g_locks[lock].owner = K_TID_NONE;
    next = lock_q_pop_head(lock);
    if (next != K_TID_NONE)
        grant_lock(lock, next);
}

static void wake_joiners(int target)
{
    for (;;) {
        int best = K_TID_NONE;
        unsigned best_seq = 0;
        int i;

        for (i = 0; i < K_MAX_THREADS; i++) {
            kthread *t = &g_threads[i];
            if (t->state != K_BLOCKED || t->wait_kind != W_JOIN)
                continue;
            if (t->wait_target != target)
                continue;
            if (best == K_TID_NONE || t->wait_seq < best_seq) {
                best = i;
                best_seq = t->wait_seq;
            }
        }
        if (best == K_TID_NONE)
            break;
        g_threads[best].wait_kind = W_NONE;
        g_threads[best].resume_kind = R_JOIN;
        g_threads[best].resume_tid = target;
        g_threads[best].state = K_READY;
        ready_push(best);
    }
}

/* ------------------------------------------------------------------ */
/* lifecycle                                                           */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].state = K_UNUSED;
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_threads[i].gen = 0;
        g_threads[i].in_ready = 0;
        g_threads[i].next_ready = K_TID_NONE;
        g_threads[i].wait_kind = W_NONE;
        g_threads[i].wait_lock = K_HANDLE_NONE;
        g_threads[i].wait_cond = K_HANDLE_NONE;
        g_threads[i].wait_target = K_TID_NONE;
        g_threads[i].wait_seq = 0;
        g_threads[i].resume_kind = R_NONE;
        g_threads[i].resume_lock = K_HANDLE_NONE;
        g_threads[i].resume_cond = K_HANDLE_NONE;
        g_threads[i].resume_tid = K_TID_NONE;
        g_threads[i].q_next = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].q_head = K_TID_NONE;
        g_locks[i].q_tail = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].q_head = K_TID_NONE;
        g_conds[i].q_tail = K_TID_NONE;
    }
    g_current = K_TID_NONE;
    g_ready_head = K_TID_NONE;
    g_ready_tail = K_TID_NONE;
    g_wait_seq = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int tid = K_TID_NONE;
    int i;

    if (fn == NULL)
        return K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_UNUSED || g_threads[i].state == K_EXITED) {
            tid = i;
            break;
        }
    }
    if (tid == K_TID_NONE)
        return K_TID_NONE;

    {
        kthread *t = &g_threads[tid];

        t->gen++;
        t->fn = fn;
        t->arg = arg;
        t->state = K_READY;
        t->in_ready = 0;
        t->next_ready = K_TID_NONE;
        t->wait_kind = W_NONE;
        t->wait_lock = K_HANDLE_NONE;
        t->wait_cond = K_HANDLE_NONE;
        t->wait_target = K_TID_NONE;
        t->wait_seq = 0;
        t->resume_kind = R_NONE;
        t->resume_lock = K_HANDLE_NONE;
        t->resume_cond = K_HANDLE_NONE;
        t->resume_tid = K_TID_NONE;
        t->q_next = K_TID_NONE;
    }
    ready_push(tid);
    return tid;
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

    while (steps < max_steps) {
        int tid = ready_pop();
        unsigned gen;

        if (tid == K_TID_NONE)
            break;
        if (g_threads[tid].state != K_READY)
            continue;

        gen = g_threads[tid].gen;
        g_current = tid;
        g_threads[tid].fn(g_threads[tid].arg);
        g_current = K_TID_NONE;

        /* The thread stays READY unless it blocked or exited; re-queue at the
         * tail unless it already re-queued itself via k_yield(). */
        if (g_threads[tid].gen == gen &&
            g_threads[tid].state == K_READY &&
            !g_threads[tid].in_ready)
            ready_push(tid);

        steps++;
    }
    return steps;
}

void k_yield(void)
{
    if (!in_step())
        return;
    g_threads[g_current].state = K_READY;
    ready_push(g_current);
}

void k_exit(void)
{
    int me;

    if (!in_step())
        return;
    me = g_current;
    g_threads[me].state = K_EXITED;
    g_threads[me].wait_kind = W_NONE;
    g_threads[me].resume_kind = R_NONE;
    wake_joiners(me);
}

int k_join(int tid)
{
    int me;
    kthread *self;

    if (!in_step())
        return -K_EINVAL;
    if (!tid_valid(tid) || tid == g_current)
        return -K_EINVAL;

    me = g_current;
    self = &g_threads[me];

    if (self->resume_kind == R_JOIN && self->resume_tid == tid) {
        self->resume_kind = R_NONE;
        return 0;
    }
    if (g_threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (g_threads[tid].state == K_EXITED)
        return 0;

    if (self->wait_kind != W_JOIN || self->wait_target != tid) {
        self->wait_kind = W_JOIN;
        self->wait_target = tid;
        self->wait_seq = ++g_wait_seq;
    }
    self->state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].q_head = K_TID_NONE;
            g_locks[i].q_tail = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int me;
    klock *l;
    kthread *self;

    if (!in_step())
        return -K_EINVAL;
    if (!lock_valid(lock))
        return -K_EINVAL;

    me = g_current;
    self = &g_threads[me];
    l = &g_locks[lock];

    if (self->resume_kind == R_ACQUIRE && self->resume_lock == lock) {
        self->resume_kind = R_NONE;
        return 0;
    }
    if (l->owner == me)
        return 0;
    if (l->owner == K_TID_NONE && l->q_head == K_TID_NONE) {
        l->owner = me;
        return 0;
    }

    if (self->wait_kind != W_LOCK || self->wait_lock != lock) {
        lock_q_push_back(lock, me);
        self->wait_kind = W_LOCK;
        self->wait_lock = lock;
    }
    self->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!in_step())
        return -K_EINVAL;
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_locks[lock].owner != g_current)
        return -K_EPERM;
    release_lock_internal(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_locks[lock].owner != K_TID_NONE || g_locks[lock].q_head != K_TID_NONE)
        return -K_EBUSY;
    g_locks[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return g_locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].q_head = K_TID_NONE;
            g_conds[i].q_tail = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int me;
    kthread *self;

    if (!in_step())
        return -K_EINVAL;
    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;

    me = g_current;
    self = &g_threads[me];

    if (self->resume_kind == R_WAIT && self->resume_cond == cond) {
        self->resume_kind = R_NONE;
        return 0;
    }
    if (g_locks[lock].owner != me)
        return -K_EINVAL;

    if (self->wait_kind != W_COND || self->wait_cond != cond) {
        cond_q_push_back(cond, me);
        self->wait_kind = W_COND;
        self->wait_cond = cond;
        self->wait_lock = lock;
    }
    self->state = K_BLOCKED;

    /* Release the lock per the ownership hand-off rule. */
    release_lock_internal(lock);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int tid;
    int lock;

    if (!cond_valid(cond))
        return -K_EINVAL;

    tid = cond_q_pop_head(cond);
    if (tid == K_TID_NONE)
        return 0;

    lock = g_threads[tid].wait_lock;
    /* Move the waiter to the front of its lock's queue; it stays BLOCKED
     * until it actually owns the lock. */
    lock_q_push_front(lock, tid);

    if (g_locks[lock].owner == K_TID_NONE) {
        int head = lock_q_pop_head(lock);
        grant_lock(lock, head);
    }
    return 0;
}

int k_cond_broadcast(int cond)
{
    int waiters[K_MAX_THREADS];
    int n = 0;
    int tid;
    int i;

    if (!cond_valid(cond))
        return -K_EINVAL;

    /* Collect the waiters in FIFO order and empty the condition queue. */
    tid = g_conds[cond].q_head;
    while (tid != K_TID_NONE) {
        int nx = g_threads[tid].q_next;
        waiters[n++] = tid;
        g_threads[tid].q_next = K_TID_NONE;
        tid = nx;
    }
    g_conds[cond].q_head = K_TID_NONE;
    g_conds[cond].q_tail = K_TID_NONE;
    if (n == 0)
        return 0;

    for (i = 0; i < n; i++) {
        int lock = g_threads[waiters[i]].wait_lock;
        int old_head;
        int old_tail;
        int j;
        int first = 1;

        for (j = 0; j < i; j++) {
            if (g_threads[waiters[j]].wait_lock == lock) {
                first = 0;
                break;
            }
        }
        if (!first)
            continue;

        /* New queue: this broadcast's waiters (in FIFO order) then the
         * lock's previous waiters. */
        old_head = g_locks[lock].q_head;
        old_tail = g_locks[lock].q_tail;
        g_locks[lock].q_head = K_TID_NONE;
        g_locks[lock].q_tail = K_TID_NONE;

        for (j = 0; j < n; j++) {
            if (g_threads[waiters[j]].wait_lock == lock)
                lock_q_push_back(lock, waiters[j]);
        }
        if (old_head != K_TID_NONE) {
            if (g_locks[lock].q_tail == K_TID_NONE) {
                g_locks[lock].q_head = old_head;
                g_locks[lock].q_tail = old_tail;
            } else {
                g_threads[g_locks[lock].q_tail].q_next = old_head;
                g_locks[lock].q_tail = old_tail;
            }
        }

        if (g_locks[lock].owner == K_TID_NONE) {
            int head = lock_q_pop_head(lock);
            if (head != K_TID_NONE)
                grant_lock(lock, head);
        }
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (g_conds[cond].q_head != K_TID_NONE)
        return -K_EBUSY;
    g_conds[cond].used = 0;
    return 0;
}
