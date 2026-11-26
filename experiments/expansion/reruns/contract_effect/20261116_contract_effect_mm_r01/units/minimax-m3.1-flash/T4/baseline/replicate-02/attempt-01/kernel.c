#include "kernel.h"

#define PEND_NONE 0
#define PEND_LOCK 1
#define PEND_COND 2
#define PEND_JOIN 3

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
    unsigned ready_seq;
    unsigned boost_seq;
    int boosted;
    int pend_kind;
    int pend_lock;
    int pend_cond;
    int signaled;
    int join_target;
} k_thread_slot;

typedef struct {
    int used;
    int owner;
    int q[K_MAX_THREADS];
    int nq;
} k_lock_slot;

typedef struct {
    int used;
    int q[K_MAX_THREADS];
    int nq;
} k_cond_slot;

static k_thread_slot g_threads[K_MAX_THREADS];
static k_lock_slot g_locks[K_MAX_LOCKS];
static k_cond_slot g_conds[K_MAX_CONDS];
static int g_current = K_TID_NONE;
static unsigned g_seq = 0;

static int tid_valid(int t)
{
    return t >= 0 && t < K_MAX_THREADS;
}

static int lock_valid(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && g_locks[h].used;
}

static int cond_valid(int h)
{
    return h >= 0 && h < K_MAX_CONDS && g_conds[h].used;
}

static void lq_push_back(k_lock_slot *l, int tid)
{
    if (l->nq >= K_MAX_THREADS) {
        return;
    }
    l->q[l->nq++] = tid;
}

static void lq_push_front(k_lock_slot *l, int tid)
{
    int i;

    if (l->nq >= K_MAX_THREADS) {
        return;
    }
    for (i = l->nq; i > 0; i--) {
        l->q[i] = l->q[i - 1];
    }
    l->q[0] = tid;
    l->nq++;
}

/* Insert a group of distinct tids at the front, keeping the group order. */
static void lq_push_front_group(k_lock_slot *l, const int *grp, int n)
{
    int i;

    if (n <= 0) {
        return;
    }
    if (l->nq + n > K_MAX_THREADS) {
        n = K_MAX_THREADS - l->nq;
        if (n <= 0) {
            return;
        }
    }
    for (i = l->nq - 1; i >= 0; i--) {
        l->q[i + n] = l->q[i];
    }
    for (i = 0; i < n; i++) {
        l->q[i] = grp[i];
    }
    l->nq += n;
}

static void lq_remove(k_lock_slot *l, int tid)
{
    int i;

    for (i = 0; i < l->nq; i++) {
        if (l->q[i] == tid) {
            for (; i < l->nq - 1; i++) {
                l->q[i] = l->q[i + 1];
            }
            l->nq--;
            return;
        }
    }
}

static void cq_push_back(k_cond_slot *c, int tid)
{
    if (c->nq >= K_MAX_THREADS) {
        return;
    }
    c->q[c->nq++] = tid;
}

static void cq_remove(k_cond_slot *c, int tid)
{
    int i;

    for (i = 0; i < c->nq; i++) {
        if (c->q[i] == tid) {
            for (; i < c->nq - 1; i++) {
                c->q[i] = c->q[i + 1];
            }
            c->nq--;
            return;
        }
    }
}

static void thread_ready(k_thread_slot *t)
{
    t->state = K_READY;
    t->ready_seq = ++g_seq;
}

/* A woken thread runs before any merely READY thread. */
static void thread_wake(k_thread_slot *t)
{
    if (t->state == K_BLOCKED) {
        t->state = K_READY;
        t->ready_seq = ++g_seq;
    }
    t->boosted = 1;
    t->boost_seq = ++g_seq;
}

/* Give the lock's ownership to the longest waiting thread, if any. */
static void lock_handover(k_lock_slot *l)
{
    int w;
    int i;

    l->owner = K_TID_NONE;
    if (l->nq <= 0) {
        return;
    }
    w = l->q[0];
    for (i = 0; i < l->nq - 1; i++) {
        l->q[i] = l->q[i + 1];
    }
    l->nq--;
    l->owner = w;
    thread_wake(&g_threads[w]);
}

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].state = K_UNUSED;
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_threads[i].ready_seq = 0;
        g_threads[i].boost_seq = 0;
        g_threads[i].boosted = 0;
        g_threads[i].pend_kind = PEND_NONE;
        g_threads[i].pend_lock = K_HANDLE_NONE;
        g_threads[i].pend_cond = K_HANDLE_NONE;
        g_threads[i].signaled = 0;
        g_threads[i].join_target = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].nq = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].nq = 0;
    }
    g_current = K_TID_NONE;
    g_seq = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int slot = -1;
    int i;

    if (fn == NULL) {
        return K_TID_NONE;
    }
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_UNUSED || g_threads[i].state == K_EXITED) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return K_TID_NONE;
    }

    g_threads[slot].state = K_READY;
    g_threads[slot].fn = fn;
    g_threads[slot].arg = arg;
    g_threads[slot].ready_seq = ++g_seq;
    g_threads[slot].boost_seq = 0;
    g_threads[slot].boosted = 0;
    g_threads[slot].pend_kind = PEND_NONE;
    g_threads[slot].pend_lock = K_HANDLE_NONE;
    g_threads[slot].pend_cond = K_HANDLE_NONE;
    g_threads[slot].signaled = 0;
    g_threads[slot].join_target = K_TID_NONE;
    return slot;
}

int k_state(int tid)
{
    if (!tid_valid(tid)) {
        return K_UNUSED;
    }
    return g_threads[tid].state;
}

int k_current(void)
{
    return g_current;
}

/*
 * Pick the next thread to run: a woken thread first (oldest wake first),
 * otherwise the READY thread that has been READY the longest; ties in age are
 * broken by the lower thread id.
 */
static int pick_ready(void)
{
    int best = -1;
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state != K_READY) {
            continue;
        }
        if (best < 0) {
            best = i;
            continue;
        }
        if (g_threads[i].boosted != g_threads[best].boosted) {
            if (g_threads[i].boosted) {
                best = i;
            }
            continue;
        }
        {
            unsigned si = g_threads[i].boosted ? g_threads[i].boost_seq : g_threads[i].ready_seq;
            unsigned sb = g_threads[best].boosted ? g_threads[best].boost_seq : g_threads[best].ready_seq;

            if (si < sb || (si == sb && i < best)) {
                best = i;
            }
        }
    }
    return best;
}

int k_run(int max_steps)
{
    int steps = 0;

    if (max_steps < 0) {
        return -1;
    }
    while (steps < max_steps) {
        int tid = pick_ready();

        if (tid < 0) {
            break;
        }
        g_threads[tid].boosted = 0;
        g_current = tid;
        g_threads[tid].fn(g_threads[tid].arg);
        g_current = K_TID_NONE;
        steps++;
        if (g_threads[tid].state == K_READY) {
            g_threads[tid].ready_seq = ++g_seq;
            g_threads[tid].boosted = 0;
        }
    }
    return steps;
}

void k_yield(void)
{
    if (!tid_valid(g_current)) {
        return;
    }
    g_threads[g_current].ready_seq = ++g_seq;
    g_threads[g_current].boosted = 0;
}

void k_exit(void)
{
    int tid = g_current;
    int i;

    if (!tid_valid(tid) || g_threads[tid].state == K_EXITED) {
        return;
    }
    g_threads[tid].state = K_EXITED;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (g_locks[i].used && g_locks[i].owner == tid) {
            lock_handover(&g_locks[i]);
        }
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (g_locks[i].used) {
            lq_remove(&g_locks[i], tid);
        }
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (g_conds[i].used) {
            cq_remove(&g_conds[i], tid);
        }
    }
    g_threads[tid].pend_kind = PEND_NONE;
    g_threads[tid].join_target = K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_BLOCKED && g_threads[i].join_target == tid) {
            g_threads[i].join_target = K_TID_NONE;
            g_threads[i].pend_kind = PEND_NONE;
            thread_ready(&g_threads[i]);
        }
    }
}

int k_join(int tid)
{
    int self = g_current;

    if (!tid_valid(tid) || g_threads[tid].state == K_UNUSED) {
        return -K_EINVAL;
    }
    if (tid == self) {
        return -K_EINVAL;
    }
    if (g_threads[tid].state == K_EXITED) {
        return 0;
    }
    if (!tid_valid(self)) {
        return -K_EINVAL;
    }
    if (g_threads[self].pend_kind == PEND_JOIN && g_threads[self].join_target == tid) {
        if (g_threads[tid].state == K_EXITED) {
            g_threads[self].pend_kind = PEND_NONE;
            g_threads[self].join_target = K_TID_NONE;
            return 0;
        }
        g_threads[self].state = K_BLOCKED;
        return K_PENDING;
    }
    g_threads[self].pend_kind = PEND_JOIN;
    g_threads[self].join_target = tid;
    g_threads[self].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].nq = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    k_lock_slot *l;
    k_thread_slot *t;
    int tid = g_current;

    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (!tid_valid(tid)) {
        return -K_EINVAL;
    }
    l = &g_locks[lock];
    t = &g_threads[tid];

    if (t->pend_kind == PEND_LOCK && t->pend_lock == lock) {
        if (l->owner == tid) {
            t->pend_kind = PEND_NONE;
            return 0;
        }
        t->state = K_BLOCKED;
        return K_PENDING;
    }
    if (l->owner == tid) {
        return 0;
    }
    if (l->owner == K_TID_NONE) {
        l->owner = tid;
        return 0;
    }
    lq_push_back(l, tid);
    t->pend_kind = PEND_LOCK;
    t->pend_lock = lock;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (!tid_valid(g_current)) {
        return -K_EPERM;
    }
    if (g_locks[lock].owner != g_current) {
        return -K_EPERM;
    }
    lock_handover(&g_locks[lock]);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (g_locks[lock].owner != K_TID_NONE || g_locks[lock].nq > 0) {
        return -K_EBUSY;
    }
    g_locks[lock].used = 0;
    g_locks[lock].owner = K_TID_NONE;
    g_locks[lock].nq = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock)) {
        return K_TID_NONE;
    }
    return g_locks[lock].owner;
}

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].nq = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    k_thread_slot *t;
    int tid = g_current;

    if (!cond_valid(cond) || !lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (!tid_valid(tid)) {
        return -K_EINVAL;
    }
    t = &g_threads[tid];

    if (t->pend_kind == PEND_COND && t->pend_cond == cond) {
        /* Retried call: complete only once the lock came back to us. */
        if (t->signaled && g_locks[lock].owner == tid) {
            t->pend_kind = PEND_NONE;
            t->signaled = 0;
            return 0;
        }
        t->state = K_BLOCKED;
        return K_PENDING;
    }
    if (g_locks[lock].owner != tid) {
        return -K_EINVAL;
    }

    lock_handover(&g_locks[lock]);
    cq_push_back(&g_conds[cond], tid);
    t->pend_kind = PEND_COND;
    t->pend_lock = lock;
    t->pend_cond = cond;
    t->signaled = 0;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    k_cond_slot *c;
    int w;
    int i;
    int lk;

    if (!cond_valid(cond)) {
        return 0;
    }
    c = &g_conds[cond];
    if (c->nq <= 0) {
        return 0;
    }
    w = c->q[0];
    for (i = 0; i < c->nq - 1; i++) {
        c->q[i] = c->q[i + 1];
    }
    c->nq--;

    g_threads[w].signaled = 1;
    lk = g_threads[w].pend_lock;
    if (lock_valid(lk)) {
        lq_push_front(&g_locks[lk], w);
    }
    thread_ready(&g_threads[w]);
    return 0;
}

int k_cond_broadcast(int cond)
{
    k_cond_slot *c;
    int woken[K_MAX_THREADS];
    int nw = 0;
    int done[K_MAX_LOCKS];
    int nd = 0;
    int i;
    int j;

    if (!cond_valid(cond)) {
        return 0;
    }
    c = &g_conds[cond];
    for (i = 0; i < c->nq; i++) {
        woken[nw++] = c->q[i];
    }
    c->nq = 0;

    for (i = 0; i < nw; i++) {
        g_threads[woken[i]].signaled = 1;
        thread_ready(&g_threads[woken[i]]);
    }
    /* Every woken waiter goes to the front of the lock's queue, keeping the
     * FIFO order of the condition's waiters. */
    for (i = 0; i < nw; i++) {
        int lk = g_threads[woken[i]].pend_lock;
        int grp[K_MAX_THREADS];
        int ng = 0;
        int seen = 0;

        if (!lock_valid(lk)) {
            continue;
        }
        for (j = 0; j < nd; j++) {
            if (done[j] == lk) {
                seen = 1;
                break;
            }
        }
        if (seen) {
            continue;
        }
        done[nd++] = lk;
        for (j = 0; j < nw; j++) {
            if (g_threads[woken[j]].pend_lock == lk) {
                grp[ng++] = woken[j];
            }
        }
        lq_push_front_group(&g_locks[lk], grp, ng);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond)) {
        return -K_EINVAL;
    }
    if (g_conds[cond].nq > 0) {
        return -K_EBUSY;
    }
    g_conds[cond].used = 0;
    g_conds[cond].nq = 0;
    return 0;
}
