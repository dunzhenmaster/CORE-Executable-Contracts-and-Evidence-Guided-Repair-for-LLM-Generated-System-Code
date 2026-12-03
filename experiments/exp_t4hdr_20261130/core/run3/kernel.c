#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in the fixed tables below; there is no allocator use,
 * no real threading, no signals and no atomics.  The caller drives progress with
 * k_run(); one step invokes exactly one READY thread function once.
 */

#define QCAP K_MAX_THREADS

typedef struct {
    int                state;         /* K_UNUSED/K_READY/K_BLOCKED/K_EXITED */
    k_thread_fn        fn;
    void              *arg;
    unsigned long long seq;           /* READY age; smaller == waited longer    */
    int                enqueued;      /* currently placed in the READY order   */
    int                wait_lock;     /* lock tied to the pending blocking call */
    int                wait_cond;     /* cond tied to a pending k_cond_wait     */
    int                cond_granted;  /* lock obtained after a cond wakeup      */
    int                join_woken;    /* tid whose exit woke this joiner        */
    int                join_q[QCAP];  /* threads blocked in k_join(this tid)    */
    int                join_n;
} kthread;

typedef struct {
    int used;
    int owner;                        /* tid or K_TID_NONE */
    int q[QCAP];                      /* FIFO waiters      */
    int qn;
} klock;

typedef struct {
    int used;
    int q[QCAP];                      /* FIFO waiters */
    int qn;
} kcond;

static kthread g_th[K_MAX_THREADS];
static klock   g_lk[K_MAX_LOCKS];
static kcond   g_cd[K_MAX_CONDS];
static int     g_cur = K_TID_NONE;
static unsigned long long g_seq = 1;

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static unsigned long long next_seq(void)
{
    return g_seq++;
}

static int tid_ok(int tid)
{
    return tid >= 0 && tid < K_MAX_THREADS;
}

static int lock_ok(int lock)
{
    return lock >= 0 && lock < K_MAX_LOCKS && g_lk[lock].used;
}

static int cond_ok(int cond)
{
    return cond >= 0 && cond < K_MAX_CONDS && g_cd[cond].used;
}

/* Put a thread at the back of the READY order. */
static void make_ready(int tid)
{
    g_th[tid].state = K_READY;
    g_th[tid].seq = next_seq();
    g_th[tid].enqueued = 1;
}

static void lq_push_back(int lock, int tid)
{
    g_lk[lock].q[g_lk[lock].qn++] = tid;
}

static void lq_insert(int lock, int idx, int tid)
{
    int i;
    for (i = g_lk[lock].qn; i > idx; --i)
        g_lk[lock].q[i] = g_lk[lock].q[i - 1];
    g_lk[lock].q[idx] = tid;
    g_lk[lock].qn++;
}

static int lq_pop_front(int lock)
{
    int i;
    int tid = g_lk[lock].q[0];
    for (i = 1; i < g_lk[lock].qn; ++i)
        g_lk[lock].q[i - 1] = g_lk[lock].q[i];
    g_lk[lock].qn--;
    return tid;
}

static int cq_pop_front(int cond)
{
    int i;
    int tid = g_cd[cond].q[0];
    for (i = 1; i < g_cd[cond].qn; ++i)
        g_cd[cond].q[i - 1] = g_cd[cond].q[i];
    g_cd[cond].qn--;
    return tid;
}

/*
 * Give up ownership of `lock`: hand it directly to the longest waiting thread
 * (which becomes READY and whose retried call will then return 0), or clear the
 * owner when nobody is queued.
 */
static void lock_handoff(int lock)
{
    if (g_lk[lock].qn > 0) {
        int tid = lq_pop_front(lock);
        g_lk[lock].owner = tid;
        if (g_th[tid].wait_cond >= 0)
            g_th[tid].cond_granted = 1;
        make_ready(tid);
    } else {
        g_lk[lock].owner = K_TID_NONE;
    }
}

/* ------------------------------------------------------------------ */
/* life cycle and threads                                              */
/* ------------------------------------------------------------------ */

static void reset_thread(int i)
{
    int j;
    g_th[i].state = K_UNUSED;
    g_th[i].fn = 0;
    g_th[i].arg = 0;
    g_th[i].seq = 0;
    g_th[i].enqueued = 0;
    g_th[i].wait_lock = K_TID_NONE;
    g_th[i].wait_cond = K_TID_NONE;
    g_th[i].cond_granted = 0;
    g_th[i].join_woken = K_TID_NONE;
    g_th[i].join_n = 0;
    for (j = 0; j < QCAP; ++j)
        g_th[i].join_q[j] = K_TID_NONE;
}

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; ++i)
        reset_thread(i);

    for (i = 0; i < K_MAX_LOCKS; ++i) {
        int j;
        g_lk[i].used = 0;
        g_lk[i].owner = K_TID_NONE;
        g_lk[i].qn = 0;
        for (j = 0; j < QCAP; ++j)
            g_lk[i].q[j] = K_TID_NONE;
    }

    for (i = 0; i < K_MAX_CONDS; ++i) {
        int j;
        g_cd[i].used = 0;
        g_cd[i].qn = 0;
        for (j = 0; j < QCAP; ++j)
            g_cd[i].q[j] = K_TID_NONE;
    }

    g_cur = K_TID_NONE;
    g_seq = 1;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == 0)
        return K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; ++i) {
        if (g_th[i].state == K_UNUSED || g_th[i].state == K_EXITED) {
            reset_thread(i);
            g_th[i].fn = fn;
            g_th[i].arg = arg;
            make_ready(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (!tid_ok(tid))
        return K_UNUSED;
    return g_th[tid].state;
}

int k_current(void)
{
    return g_cur;
}

int k_run(int max_steps)
{
    int steps = 0;

    if (max_steps < 0)
        return -1;

    while (steps < max_steps) {
        int best = K_TID_NONE;
        int i;

        for (i = 0; i < K_MAX_THREADS; ++i) {
            kthread *t = &g_th[i];
            if (t->state != K_READY || !t->enqueued)
                continue;
            if (best < 0 || t->seq < g_th[best].seq ||
                (t->seq == g_th[best].seq && i < best))
                best = i;
        }
        if (best < 0)
            break;

        {
            kthread *t = &g_th[best];
            t->enqueued = 0;
            g_cur = best;
            t->fn(t->arg);
            g_cur = K_TID_NONE;
            if (t->state == K_READY && !t->enqueued)
                make_ready(best);
        }
        steps++;
    }
    return steps;
}

void k_yield(void)
{
    kthread *t;

    if (g_cur < 0)
        return;
    t = &g_th[g_cur];
    if (t->state != K_READY)
        return;
    if (!t->enqueued) {
        t->seq = next_seq();
        t->enqueued = 1;
    }
}

void k_exit(void)
{
    kthread *t;
    int i;
    int self;

    if (g_cur < 0)
        return;
    self = g_cur;
    t = &g_th[self];
    t->state = K_EXITED;
    t->enqueued = 0;

    /* Wake everyone blocked in k_join(self), in the order they arrived. */
    for (i = 0; i < t->join_n; ++i) {
        int w = t->join_q[i];
        g_th[w].join_woken = self;
        make_ready(w);
    }
    t->join_n = 0;
}

int k_join(int tid)
{
    kthread *t;
    int i;

    if (!tid_ok(tid))
        return -K_EINVAL;
    if (g_cur < 0)
        return -K_EINVAL;
    if (tid == g_cur)
        return -K_EINVAL;

    t = &g_th[g_cur];

    if (t->join_woken == tid) {
        t->join_woken = K_TID_NONE;
        return 0;
    }
    if (g_th[tid].state == K_EXITED)
        return 0;
    if (g_th[tid].state == K_UNUSED || g_th[tid].fn == 0)
        return -K_EINVAL;

    for (i = 0; i < g_th[tid].join_n; ++i) {
        if (g_th[tid].join_q[i] == g_cur)
            break;
    }
    if (i == g_th[tid].join_n && g_th[tid].join_n < QCAP)
        g_th[tid].join_q[g_th[tid].join_n++] = g_cur;

    t->state = K_BLOCKED;
    t->enqueued = 0;
    t->wait_lock = K_TID_NONE;
    t->wait_cond = K_TID_NONE;
    t->cond_granted = 0;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; ++i) {
        if (!g_lk[i].used) {
            int j;
            g_lk[i].used = 1;
            g_lk[i].owner = K_TID_NONE;
            g_lk[i].qn = 0;
            for (j = 0; j < QCAP; ++j)
                g_lk[i].q[j] = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    kthread *t;

    if (!lock_ok(lock))
        return -K_EINVAL;
    if (g_cur < 0)
        return -K_EINVAL;

    t = &g_th[g_cur];

    if (g_lk[lock].owner == g_cur) {
        /* Ownership was handed over (or already held); the call completes. */
        if (t->wait_cond < 0)
            t->wait_lock = K_TID_NONE;
        return 0;
    }

    if (g_lk[lock].owner == K_TID_NONE && g_lk[lock].qn == 0) {
        g_lk[lock].owner = g_cur;
        t->wait_lock = K_TID_NONE;
        t->wait_cond = K_TID_NONE;
        t->cond_granted = 0;
        return 0;
    }

    /* Held by someone else: join the FIFO queue and block. */
    lq_push_back(lock, g_cur);
    t->wait_lock = lock;
    t->wait_cond = K_TID_NONE;
    t->cond_granted = 0;
    t->state = K_BLOCKED;
    t->enqueued = 0;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!lock_ok(lock))
        return -K_EINVAL;
    if (g_cur < 0)
        return -K_EINVAL;
    if (g_lk[lock].owner != g_cur)
        return -K_EPERM;

    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_ok(lock))
        return -K_EINVAL;
    if (g_lk[lock].owner != K_TID_NONE || g_lk[lock].qn > 0)
        return -K_EBUSY;

    g_lk[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_ok(lock))
        return K_TID_NONE;
    return g_lk[lock].owner;
}

/* ------------------------------------------------------------------ */
/* condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; ++i) {
        if (!g_cd[i].used) {
            int j;
            g_cd[i].used = 1;
            g_cd[i].qn = 0;
            for (j = 0; j < QCAP; ++j)
                g_cd[i].q[j] = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    kthread *t;

    if (!cond_ok(cond) || !lock_ok(lock))
        return -K_EINVAL;
    if (g_cur < 0)
        return -K_EINVAL;
    if (g_lk[lock].owner != g_cur)
        return -K_EINVAL;

    t = &g_th[g_cur];

    /* Woken by signal/broadcast and the lock is owned again: done. */
    if (t->cond_granted && t->wait_cond == cond && t->wait_lock == lock) {
        t->cond_granted = 0;
        t->wait_cond = K_TID_NONE;
        t->wait_lock = K_TID_NONE;
        return 0;
    }

    /* First time (or a fresh wait): queue on the condition, then release. */
    t->cond_granted = 0;
    t->wait_cond = cond;
    t->wait_lock = lock;
    g_cd[cond].q[g_cd[cond].qn++] = g_cur;
    t->state = K_BLOCKED;
    t->enqueued = 0;

    lock_handoff(lock);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int tid;
    int lock;
    kthread *t;

    if (!cond_ok(cond))
        return -K_EINVAL;
    if (g_cd[cond].qn == 0)
        return 0; /* nothing remembered */

    tid = cq_pop_front(cond);
    t = &g_th[tid];
    lock = t->wait_lock;

    if (lock < 0 || lock >= K_MAX_LOCKS || !g_lk[lock].used) {
        /* Defensive: cannot happen for a waiter created by k_cond_wait. */
        t->cond_granted = 1;
        make_ready(tid);
        return 0;
    }

    /* Move to the front of the lock's queue; stays BLOCKED unless it is free. */
    lq_insert(lock, 0, tid);
    if (g_lk[lock].owner == K_TID_NONE)
        lock_handoff(lock);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int n;
    int i;
    int ins[K_MAX_LOCKS];
    int used[K_MAX_LOCKS];
    kcond *c;

    if (!cond_ok(cond))
        return -K_EINVAL;
    c = &g_cd[cond];
    if (c->qn == 0)
        return 0;

    for (i = 0; i < K_MAX_LOCKS; ++i) {
        ins[i] = 0;
        used[i] = 0;
    }

    n = c->qn;
    for (i = 0; i < n; ++i) {
        int tid = c->q[i];
        kthread *t = &g_th[tid];
        int lock = t->wait_lock;

        if (lock < 0 || lock >= K_MAX_LOCKS || !g_lk[lock].used) {
            t->cond_granted = 1;
            make_ready(tid);
            continue;
        }
        /* Preserve the waiters' relative order at the front of the queue. */
        lq_insert(lock, ins[lock], tid);
        ins[lock]++;
        used[lock] = 1;
    }
    c->qn = 0;

    /* A free lock goes to the head of the queue only; the rest stay blocked. */
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        if (used[i] && g_lk[i].owner == K_TID_NONE && g_lk[i].qn > 0)
            lock_handoff(i);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_ok(cond))
        return -K_EINVAL;
    if (g_cd[cond].qn > 0)
        return -K_EBUSY;

    g_cd[cond].used = 0;
    return 0;
}
