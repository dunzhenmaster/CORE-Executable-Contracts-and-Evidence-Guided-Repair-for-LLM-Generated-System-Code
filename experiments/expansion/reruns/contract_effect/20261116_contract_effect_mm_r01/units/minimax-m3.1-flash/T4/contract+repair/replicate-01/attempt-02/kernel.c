#include <setjmp.h>

#include "kernel.h"

/* Internal bookkeeping. Fixed tables only: no allocation, no threads. */

enum {
    P_NONE = 0,
    P_LOCK = 1,
    P_COND = 2,
    P_JOIN = 3
};

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    unsigned long ready_seq; /* age while READY: smaller == READY longer */
    int pending;             /* kind of blocking call in flight */
    int pend_lock;
    int pend_cond;
    int pend_join;
    unsigned long join_seq; /* order in which the thread entered the join */
} k_thread_slot;

typedef struct {
    int used;
    int owner; /* tid or K_TID_NONE */
    int q[K_MAX_THREADS];
    int qn;
} k_lock_slot;

typedef struct {
    int used;
    int q[K_MAX_THREADS];
    int qn;
} k_cond_slot;

static k_thread_slot g_threads[K_MAX_THREADS];
static k_lock_slot g_locks[K_MAX_LOCKS];
static k_cond_slot g_conds[K_MAX_CONDS];
static unsigned long g_seq;
static unsigned long g_join_seq;
static int g_current = K_TID_NONE;
static jmp_buf *g_step_ctx;

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static int in_step(void)
{
    return g_current != K_TID_NONE;
}

static int lock_valid(int l)
{
    return l >= 0 && l < K_MAX_LOCKS && g_locks[l].used;
}

static int cond_valid(int c)
{
    return c >= 0 && c < K_MAX_CONDS && g_conds[c].used;
}

static void thread_make_ready(int tid)
{
    g_threads[tid].state = K_READY;
    g_threads[tid].ready_seq = ++g_seq;
}

static int lock_queue_contains(int l, int tid)
{
    int i;
    for (i = 0; i < g_locks[l].qn; i++)
        if (g_locks[l].q[i] == tid)
            return 1;
    return 0;
}

static void lock_queue_push_back(int l, int tid)
{
    g_locks[l].q[g_locks[l].qn++] = tid;
}

static void lock_queue_remove(int l, int tid)
{
    int i, j;
    for (i = 0; i < g_locks[l].qn; i++) {
        if (g_locks[l].q[i] == tid) {
            for (j = i + 1; j < g_locks[l].qn; j++)
                g_locks[l].q[j - 1] = g_locks[l].q[j];
            g_locks[l].qn--;
            return;
        }
    }
}

static int cond_queue_contains(int c, int tid)
{
    int i;
    for (i = 0; i < g_conds[c].qn; i++)
        if (g_conds[c].q[i] == tid)
            return 1;
    return 0;
}

static void cond_queue_push_back(int c, int tid)
{
    g_conds[c].q[g_conds[c].qn++] = tid;
}

static int cond_queue_pop_front(int c)
{
    int i;
    int t;
    if (g_conds[c].qn == 0)
        return K_TID_NONE;
    t = g_conds[c].q[0];
    for (i = 1; i < g_conds[c].qn; i++)
        g_conds[c].q[i - 1] = g_conds[c].q[i];
    g_conds[c].qn--;
    return t;
}

/* Hand the lock over to the longest waiting thread, or free it. */
static void lock_handover(int l)
{
    int t;

    while (g_locks[l].qn > 0) {
        t = g_locks[l].q[0];
        for (int i = 1; i < g_locks[l].qn; i++)
            g_locks[l].q[i - 1] = g_locks[l].q[i];
        g_locks[l].qn--;
        if (g_threads[t].state == K_EXITED)
            continue; /* the waiter is gone, drop it */
        g_locks[l].owner = t;
        if (g_threads[t].pending == P_LOCK)
            g_threads[t].pending = P_NONE;
        thread_make_ready(t);
        return;
    }
    g_locks[l].owner = K_TID_NONE;
}

/* Give up the locks held by a thread that is terminating, so that no lock
 * stays owned by an EXITED thread and queued waiters can still progress. */
static void release_owned_locks(int tid)
{
    int l;

    for (l = 0; l < K_MAX_LOCKS; l++) {
        if (!g_locks[l].used)
            continue;
        lock_queue_remove(l, tid);
        if (g_locks[l].owner == tid)
            lock_handover(l);
    }
}

/* Wake every thread blocked in k_join(tid), in the order they joined. */
static void wake_joiners(int tid)
{
    int best;
    int t;

    for (;;) {
        best = K_TID_NONE;
        for (t = 0; t < K_MAX_THREADS; t++) {
            if (g_threads[t].pending != P_JOIN || g_threads[t].pend_join != tid)
                continue;
            if (best == K_TID_NONE ||
                g_threads[t].join_seq < g_threads[best].join_seq)
                best = t;
        }
        if (best == K_TID_NONE)
            return;
        g_threads[best].pending = P_NONE;
        if (g_threads[best].state != K_EXITED)
            thread_make_ready(best);
    }
}

/* Move the waiters of a condition variable onto the front of their locks. */
static void cond_wake(int c, int all)
{
    int w[K_MAX_THREADS];
    int tmpq[K_MAX_LOCKS][K_MAX_THREADS];
    int tmpn[K_MAX_LOCKS];
    int n = 0;
    int i, l, t;

    for (i = 0; i < K_MAX_LOCKS; i++)
        tmpn[i] = 0;

    while (g_conds[c].qn > 0) {
        t = cond_queue_pop_front(c);
        w[n++] = t;
        if (!all)
            break;
    }

    for (i = 0; i < n; i++) {
        t = w[i];
        if (g_threads[t].state == K_EXITED)
            continue; /* the waiter is gone, drop it */
        l = g_threads[t].pend_lock;
        if (l >= 0 && l < K_MAX_LOCKS)
            tmpq[l][tmpn[l]++] = t;
    }

    for (l = 0; l < K_MAX_LOCKS; l++) {
        if (tmpn[l] == 0)
            continue;
        /* the waiters keep their relative order at the front of the queue */
        int old = g_locks[l].qn;
        if (old + tmpn[l] > K_MAX_THREADS)
            tmpn[l] = K_MAX_THREADS - old;
        for (i = tmpn[l] - 1; i >= 0; i--)
            g_locks[l].q[i] = tmpq[l][i];
        for (i = 0; i < old; i++)
            g_locks[l].q[tmpn[l] + i] = g_locks[l].q[old + i];
        g_locks[l].qn = tmpn[l] + old;

        if (g_locks[l].owner == K_TID_NONE) {
            t = g_locks[l].q[0];
            lock_queue_remove(l, t);
            g_locks[l].owner = t;
            thread_make_ready(t);
        }
    }

    /* waiters whose lock disappeared are woken anyway */
    for (i = 0; i < n; i++) {
        t = w[i];
        if (g_threads[t].state == K_EXITED)
            continue;
        l = g_threads[t].pend_lock;
        if (l < 0 || l >= K_MAX_LOCKS || !g_locks[l].used)
            thread_make_ready(t);
    }
}

static int pick_ready(void)
{
    int best = K_TID_NONE;
    int t;

    for (t = 0; t < K_MAX_THREADS; t++) {
        if (g_threads[t].state != K_READY)
            continue;
        if (best == K_TID_NONE || g_threads[t].ready_seq < g_threads[best].ready_seq)
            best = t;
    }
    return best;
}

/* ------------------------------------------------------------------ */
/* public API                                                          */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_threads[i].state = K_UNUSED;
        g_threads[i].ready_seq = 0;
        g_threads[i].pending = P_NONE;
        g_threads[i].pend_lock = K_HANDLE_NONE;
        g_threads[i].pend_cond = K_HANDLE_NONE;
        g_threads[i].pend_join = K_TID_NONE;
        g_threads[i].join_seq = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].qn = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].qn = 0;
    }
    g_seq = 0;
    g_join_seq = 0;
    g_current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int t;
    int slot = K_TID_NONE;

    if (fn == NULL)
        return K_TID_NONE;

    for (t = 0; t < K_MAX_THREADS; t++) {
        if (g_threads[t].state == K_UNUSED || g_threads[t].state == K_EXITED) {
            slot = t;
            break;
        }
    }
    if (slot == K_TID_NONE)
        return K_TID_NONE;

    g_threads[slot].fn = fn;
    g_threads[slot].arg = arg;
    g_threads[slot].pending = P_NONE;
    g_threads[slot].pend_lock = K_HANDLE_NONE;
    g_threads[slot].pend_cond = K_HANDLE_NONE;
    g_threads[slot].pend_join = K_TID_NONE;
    thread_make_ready(slot);
    return slot;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return g_threads[tid].state;
}

int k_current(void)
{
    return g_current;
}

/* One step: invoke the thread function once. The function may end the step
 * early with k_yield() or k_exit(); both unwind back here. */
static void run_step(int tid)
{
    jmp_buf ctx;
    jmp_buf *saved_ctx = g_step_ctx;
    int saved_cur = g_current;

    g_step_ctx = &ctx;
    g_current = tid;
    if (setjmp(ctx) == 0) {
        g_threads[tid].fn(g_threads[tid].arg);
        if (g_threads[tid].state == K_READY)
            g_threads[tid].ready_seq = ++g_seq;
    }
    g_current = saved_cur;
    g_step_ctx = saved_ctx;
}

int k_run(int max_steps)
{
    int steps = 0;
    int tid;

    if (max_steps < 0)
        return -1;

    while (steps < max_steps) {
        tid = pick_ready();
        if (tid == K_TID_NONE)
            break;
        run_step(tid);
        steps++;
    }
    return steps;
}

void k_yield(void)
{
    if (!in_step())
        return;
    /* stays READY, goes to the back of the READY queue, rest of the step ends */
    g_threads[g_current].ready_seq = ++g_seq;
    if (g_step_ctx)
        longjmp(*g_step_ctx, 1);
}

void k_exit(void)
{
    int self;

    if (!in_step())
        return;
    self = g_current;
    if (g_threads[self].state != K_EXITED) {
        g_threads[self].state = K_EXITED;
        g_threads[self].pending = P_NONE;
        release_owned_locks(self);
        wake_joiners(self);
    }
    if (g_step_ctx)
        longjmp(*g_step_ctx, 1);
}

int k_join(int tid)
{
    int self;

    if (!in_step())
        return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;

    self = g_current;
    if (tid == self)
        return -K_EINVAL;

    /* A slot that was never spawned is an unknown tid. */
    if (g_threads[tid].state == K_UNUSED)
        return -K_EINVAL;

    if (g_threads[tid].state == K_EXITED) {
        g_threads[self].pending = P_NONE;
        return 0;
    }

    if (g_threads[self].pending != P_JOIN || g_threads[self].pend_join != tid) {
        g_threads[self].pending = P_JOIN;
        g_threads[self].pend_join = tid;
        g_threads[self].join_seq = ++g_join_seq;
    }
    g_threads[self].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void)
{
    int l;

    for (l = 0; l < K_MAX_LOCKS; l++) {
        if (!g_locks[l].used) {
            g_locks[l].used = 1;
            g_locks[l].owner = K_TID_NONE;
            g_locks[l].qn = 0;
            return l;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int self;

    if (!lock_valid(lock))
        return -K_EINVAL;
    if (!in_step())
        return -K_EINVAL;

    self = g_current;
    if (g_locks[lock].owner == K_TID_NONE || g_locks[lock].owner == self) {
        g_locks[lock].owner = self;
        if (g_threads[self].pending == P_LOCK)
            g_threads[self].pending = P_NONE;
        return 0;
    }

    if (!lock_queue_contains(lock, self)) {
        lock_queue_push_back(lock, self);
        g_threads[self].pending = P_LOCK;
        g_threads[self].pend_lock = lock;
        g_threads[self].state = K_BLOCKED;
    }
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int self;

    if (!lock_valid(lock))
        return -K_EINVAL;
    if (!in_step())
        return -K_EINVAL;

    self = g_current;
    if (g_locks[lock].owner != self)
        return -K_EPERM;

    lock_handover(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_locks[lock].owner != K_TID_NONE || g_locks[lock].qn != 0)
        return -K_EBUSY;

    g_locks[lock].used = 0;
    g_locks[lock].owner = K_TID_NONE;
    g_locks[lock].qn = 0;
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
    int c;

    for (c = 0; c < K_MAX_CONDS; c++) {
        if (!g_conds[c].used) {
            g_conds[c].used = 1;
            g_conds[c].qn = 0;
            return c;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int self;

    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;
    if (!in_step())
        return -K_EINVAL;

    self = g_current;
    if (g_locks[lock].owner != self)
        return -K_EINVAL;

    if (g_threads[self].pending == P_COND && g_threads[self].pend_cond == cond) {
        /* woken by signal/broadcast and holding the lock again */
        g_threads[self].pending = P_NONE;
        return 0;
    }

    if (!cond_queue_contains(cond, self))
        cond_queue_push_back(cond, self);
    g_threads[self].pending = P_COND;
    g_threads[self].pend_cond = cond;
    g_threads[self].pend_lock = lock;
    lock_queue_remove(lock, self);
    lock_handover(lock);
    g_threads[self].state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    cond_wake(cond, 0);
    return 0;
}

int k_cond_broadcast(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    cond_wake(cond, 1);
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (g_conds[cond].qn != 0)
        return -K_EBUSY;

    g_conds[cond].used = 0;
    g_conds[cond].qn = 0;
    return 0;
}
