/*
 * kernel.c -- deterministic cooperative kernel (T4).
 *
 * No allocation, no threads, no signals, no atomics: every bit of bookkeeping
 * lives in the fixed tables below.
 *
 * Scheduling model: a thread's "ready age" is a monotonically increasing
 * ticket taken whenever the thread enters the READY queue.  The thread with the
 * smallest ticket runs next; the identity of the tickets makes the FIFO order
 * exact, and equal tickets can only appear if the counter wraps (then the lower
 * tid wins, as required).
 */

#include "kernel.h"

#include <string.h>

#define K_SEQ_NONE ((unsigned long)-1UL)

/* Per-thread bookkeeping. */
typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;              /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    unsigned long seq;      /* ready-position ticket, K_SEQ_NONE if not queued */
    int join_ok;            /* tid whose exit completed a k_join, -1 if none */
    int jq[K_MAX_THREADS];  /* threads blocked in k_join(this thread), FIFO */
    int jqlen;
    int wait_cond;          /* condition this thread is committed to, -1 if none */
    int wait_lock;          /* lock it must own again before that wait completes */
    int phase;              /* 0 = not waiting, 1 = on cond queue, 2 = reacquiring */
} kthread_t;

typedef struct {
    int used;
    int owner;              /* tid or K_TID_NONE */
    int q[K_MAX_THREADS];   /* FIFO waiters */
    int qlen;
} klock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];   /* FIFO waiters (tids) */
    int qlock[K_MAX_THREADS]; /* lock each waiter must reacquire */
    int qlen;
} kcond_t;

static kthread_t g_th[K_MAX_THREADS];
static klock_t   g_lk[K_MAX_LOCKS];
static kcond_t   g_cv[K_MAX_CONDS];

static unsigned long g_seq;     /* next ready ticket */
static int g_current;           /* tid being invoked, K_TID_NONE outside a step */
static int g_in_step;
static int g_aborted;           /* k_exit() already ran in this step */

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

/* Tid of the thread that is logically calling, or K_TID_NONE. */
static int cur(void)
{
    if (!g_in_step || g_aborted) return K_TID_NONE;
    return g_current;
}

static int lock_ok(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && g_lk[h].used;
}

static int cond_ok(int h)
{
    return h >= 0 && h < K_MAX_CONDS && g_cv[h].used;
}

/* Put a thread at the back of the READY queue. */
static void wake(int t)
{
    if (g_th[t].state == K_EXITED || g_th[t].state == K_UNUSED) return;
    g_th[t].state = K_READY;
    g_th[t].seq = g_seq++;
}

static int q_find(const int *q, int n, int t)
{
    int i;
    for (i = 0; i < n; ++i) {
        if (q[i] == t) return i;
    }
    return -1;
}

static void q_remove(int *q, int *n, int idx)
{
    int i;
    if (idx < 0 || idx >= *n) return;
    for (i = idx; i + 1 < *n; ++i) q[i] = q[i + 1];
    (*n)--;
}

static void q_insert(int *q, int *n, int pos, int t)
{
    int i;
    if (*n >= K_MAX_THREADS) return;
    if (pos < 0) pos = 0;
    if (pos > *n) pos = *n;
    for (i = *n; i > pos; --i) q[i] = q[i - 1];
    q[pos] = t;
    (*n)++;
}

static void cond_remove(int c, int idx)
{
    kcond_t *C = &g_cv[c];
    int i;
    if (idx < 0 || idx >= C->qlen) return;
    for (i = idx; i + 1 < C->qlen; ++i) {
        C->q[i] = C->q[i + 1];
        C->qlock[i] = C->qlock[i + 1];
    }
    C->qlen--;
}

/*
 * Release `lh` on behalf of its owner: hand ownership straight to the head of
 * the wait queue (that waiter becomes READY and its retried acquire returns 0),
 * or leave the lock free.  A thread that is merely READY, without a place in
 * the queue, can never take the lock in the meantime because the owner field is
 * never left unset while the queue is non-empty.
 */
static void lock_handoff(int lh)
{
    klock_t *L = &g_lk[lh];
    if (L->qlen > 0) {
        int w = L->q[0];
        q_remove(L->q, &L->qlen, 0);
        L->owner = w;
        wake(w);
    } else {
        L->owner = K_TID_NONE;
    }
}

/*
 * Move one condition waiter `w` (previously waiting on condition `c`) onto the
 * wait queue of lock `lh` at position `pos` (0 is the front).  Returns 1 if the
 * waiter was queued on the lock, 0 if it took a free lock immediately.
 *
 * The waiter only becomes READY once it actually owns the lock: if the lock is
 * free the front waiter takes ownership right away and is runnable, otherwise
 * it stays K_BLOCKED until the owner's release hands the lock over (contract
 * §6.10/§6.11).  A thread that is merely queued must never be woken.
 */
static int cond_move_to_lock(int c, int w, int lh, int pos)
{
    kthread_t *T = &g_th[w];
    klock_t *L = &g_lk[lh];

    T->phase = 2;
    T->wait_cond = c;
    T->wait_lock = lh;
    T->state = K_BLOCKED;

    if (L->owner == K_TID_NONE && L->qlen == 0) {
        L->owner = w;               /* lock was free: take it right away */
        wake(w);
        return 0;
    }
    q_insert(L->q, &L->qlen, pos, w);   /* keeps waiting for the lock */
    return 1;
}

static int pick_ready(void)
{
    int best = K_TID_NONE;
    unsigned long best_seq = 0;
    int i;

    for (i = 0; i < K_MAX_THREADS; ++i) {
        if (g_th[i].state != K_READY) continue;
        if (best == K_TID_NONE || g_th[i].seq < best_seq ||
            (g_th[i].seq == best_seq && i < best)) {
            best = i;
            best_seq = g_th[i].seq;
        }
    }
    return best;
}

/* ------------------------------------------------------------------ */
/* kernel                                                             */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    int i;

    memset(g_th, 0, sizeof g_th);
    memset(g_lk, 0, sizeof g_lk);
    memset(g_cv, 0, sizeof g_cv);

    for (i = 0; i < K_MAX_THREADS; ++i) {
        g_th[i].state = K_UNUSED;
        g_th[i].seq = K_SEQ_NONE;
        g_th[i].join_ok = K_TID_NONE;
        g_th[i].wait_cond = K_TID_NONE;
        g_th[i].wait_lock = K_TID_NONE;
        g_th[i].jqlen = 0;
        g_th[i].phase = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        g_lk[i].used = 0;
        g_lk[i].owner = K_TID_NONE;
        g_lk[i].qlen = 0;
    }
    for (i = 0; i < K_MAX_CONDS; ++i) {
        g_cv[i].used = 0;
        g_cv[i].qlen = 0;
    }

    g_seq = 1;
    g_current = K_TID_NONE;
    g_in_step = 0;
    g_aborted = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int slot = K_TID_NONE;
    int i;

    if (fn == NULL) return K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; ++i) {
        if (g_th[i].state == K_UNUSED || g_th[i].state == K_EXITED) {
            slot = i;
            break;
        }
    }
    if (slot == K_TID_NONE) return K_TID_NONE;

    g_th[slot].fn = fn;
    g_th[slot].arg = arg;
    g_th[slot].state = K_READY;
    g_th[slot].seq = g_seq++;
    g_th[slot].join_ok = K_TID_NONE;
    g_th[slot].jqlen = 0;
    g_th[slot].wait_cond = K_TID_NONE;
    g_th[slot].wait_lock = K_TID_NONE;
    g_th[slot].phase = 0;

    return slot;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return g_th[tid].state;
}

int k_current(void)
{
    return cur();
}

int k_run(int max_steps)
{
    int steps = 0;

    if (max_steps < 0) return -1;
    if (g_in_step) return -1;   /* not re-entrant */

    while (steps < max_steps) {
        int t = pick_ready();
        int st;

        if (t == K_TID_NONE) break;

        g_in_step = 1;
        g_current = t;
        g_aborted = 0;
        g_th[t].seq = K_SEQ_NONE;   /* it is running, not queued */

        g_th[t].fn(g_th[t].arg);

        st = g_th[t].state;
        g_in_step = 0;
        g_current = K_TID_NONE;
        g_aborted = 0;

        /* A thread that simply returned (or yielded) goes to the back. */
        if (st == K_READY) g_th[t].seq = g_seq++;

        steps++;
    }

    return steps;
}

void k_yield(void)
{
    int me = cur();
    if (me == K_TID_NONE) return;
    if (g_th[me].state != K_READY) return;
    g_th[me].seq = g_seq++;
}

void k_exit(void)
{
    int me;
    int i;

    if (!g_in_step || g_aborted) return;
    me = g_current;
    if (me < 0) return;

    /* A thread being terminated must not linger in any wait queue. */
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        int idx = q_find(g_lk[i].q, g_lk[i].qlen, me);
        if (idx >= 0) q_remove(g_lk[i].q, &g_lk[i].qlen, idx);
    }
    for (i = 0; i < K_MAX_CONDS; ++i) {
        int idx = q_find(g_cv[i].q, g_cv[i].qlen, me);
        if (idx >= 0) cond_remove(i, idx);
    }

    /* Do not leave locks owned by a dead thread. */
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        if (g_lk[i].used && g_lk[i].owner == me) lock_handoff(i);
    }

    g_th[me].state = K_EXITED;
    g_th[me].seq = K_SEQ_NONE;
    g_th[me].phase = 0;
    g_th[me].wait_cond = K_TID_NONE;
    g_th[me].wait_lock = K_TID_NONE;
    g_th[me].join_ok = K_TID_NONE;

    /* Wake everyone blocked in k_join(me), in join order. */
    for (i = 0; i < g_th[me].jqlen; ++i) {
        int w = g_th[me].jq[i];
        if (g_th[w].state == K_BLOCKED) {
            g_th[w].join_ok = me;
            wake(w);
        }
    }
    g_th[me].jqlen = 0;

    g_aborted = 1;
}

int k_join(int tid)
{
    int me = cur();
    kthread_t *T;

    if (tid < 0 || tid >= K_MAX_THREADS) return -K_EINVAL;
    if (g_th[tid].state == K_UNUSED) return -K_EINVAL;
    /* Needed even when the target already exited: contract §14. */
    if (me == K_TID_NONE) return -K_EINVAL;

    if (tid == me) return -K_EINVAL;
    if (g_th[me].join_ok == tid) {   /* exit already completed this join */
        g_th[me].join_ok = K_TID_NONE;
        return 0;
    }
    if (g_th[tid].state == K_EXITED) return 0;

    T = &g_th[tid];
    if (q_find(T->jq, T->jqlen, me) < 0) {
        if (T->jqlen >= K_MAX_THREADS) return -K_EINVAL;
        T->jq[T->jqlen++] = me;
    }
    g_th[me].join_ok = K_TID_NONE;
    g_th[me].state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* locks                                                              */
/* ------------------------------------------------------------------ */

int k_lock_create(void)
{
    int i;
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        if (!g_lk[i].used) {
            g_lk[i].used = 1;
            g_lk[i].owner = K_TID_NONE;
            g_lk[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int me = cur();
    klock_t *L;

    if (me == K_TID_NONE) return -K_EINVAL;
    if (!lock_ok(lock)) return -K_EINVAL;

    L = &g_lk[lock];
    if (L->owner == me) return 0;                 /* includes the retry after hand-off */
    if (L->owner == K_TID_NONE && L->qlen == 0) {
        L->owner = me;
        return 0;
    }
    if (q_find(L->q, L->qlen, me) < 0) {
        if (L->qlen >= K_MAX_THREADS) return -K_EINVAL;
        L->q[L->qlen++] = me;
    }
    g_th[me].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int me;
    klock_t *L;

    if (!lock_ok(lock)) return -K_EINVAL;
    L = &g_lk[lock];
    me = cur();
    /* Outside a step there is no caller at all: contract §14 says -K_EINVAL. */
    if (me == K_TID_NONE) return -K_EINVAL;
    if (L->owner != me) return -K_EPERM;   /* not the owner: state unchanged */
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    klock_t *L;

    if (!lock_ok(lock)) return -K_EINVAL;
    L = &g_lk[lock];
    if (L->owner != K_TID_NONE || L->qlen > 0) return -K_EBUSY;
    L->used = 0;
    L->owner = K_TID_NONE;
    L->qlen = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_ok(lock)) return K_TID_NONE;
    return g_lk[lock].owner;
}

/* ------------------------------------------------------------------ */
/* condition variables                                                */
/* ------------------------------------------------------------------ */

int k_cond_create(void)
{
    int i;
    for (i = 0; i < K_MAX_CONDS; ++i) {
        if (!g_cv[i].used) {
            g_cv[i].used = 1;
            g_cv[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int me = cur();
    kcond_t *C;
    klock_t *L;
    kthread_t *T;

    if (me == K_TID_NONE) return -K_EINVAL;
    if (!cond_ok(cond) || !lock_ok(lock)) return -K_EINVAL;

    C = &g_cv[cond];
    L = &g_lk[lock];
    T = &g_th[me];

    /* Retry of a wait that was already signalled: we only need the lock. */
    if (T->phase == 2 && T->wait_cond == cond && T->wait_lock == lock) {
        if (L->owner == me) {
            T->phase = 0;
            T->wait_cond = K_TID_NONE;
            T->wait_lock = K_TID_NONE;
            return 0;
        }
        if (q_find(L->q, L->qlen, me) < 0) {
            q_insert(L->q, &L->qlen, 0, me);  /* keep it ahead of latecomers */
        }
        T->state = K_BLOCKED;
        return K_PENDING;
    }

    if (T->phase != 0) return -K_EINVAL;   /* inconsistent re-entry */
    if (L->owner != me) return -K_EINVAL;  /* must hold the lock */

    if (q_find(C->q, C->qlen, me) >= 0) {  /* never wait twice */
        T->state = K_BLOCKED;
        return K_PENDING;
    }
    if (C->qlen >= K_MAX_THREADS) return -K_EINVAL;

    /* First wait: join the condition queue, then release the lock. */
    C->q[C->qlen] = me;
    C->qlock[C->qlen] = lock;
    C->qlen++;

    T->phase = 1;
    T->wait_cond = cond;
    T->wait_lock = lock;

    lock_handoff(lock);                    /* give the lock away per release rules */

    T->state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    kcond_t *C;
    int w;
    int lh;

    if (!cond_ok(cond)) return -K_EINVAL;
    C = &g_cv[cond];
    if (C->qlen == 0) return 0;           /* nothing remembered */

    w = C->q[0];
    lh = C->qlock[0];
    cond_remove(cond, 0);
    cond_move_to_lock(cond, w, lh, 0);   /* front of the lock's queue */
    return 0;
}

int k_cond_broadcast(int cond)
{
    kcond_t *C;
    int tids[K_MAX_THREADS];
    int locks[K_MAX_THREADS];
    int inserted[K_MAX_LOCKS];
    int n;
    int i;

    if (!cond_ok(cond)) return -K_EINVAL;
    C = &g_cv[cond];
    n = C->qlen;
    if (n == 0) return 0;

    for (i = 0; i < n; ++i) {
        tids[i] = C->q[i];
        locks[i] = C->qlock[i];
    }
    C->qlen = 0;
    for (i = 0; i < K_MAX_LOCKS; ++i) inserted[i] = 0;

    for (i = 0; i < n; ++i) {
        /* FIFO: keep the waiters in condition order ahead of older lock
         * waiters, and let only the head of a free lock run right away. */
        if (cond_move_to_lock(cond, tids[i], locks[i], inserted[locks[i]]))
            inserted[locks[i]]++;
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    kcond_t *C;

    if (!cond_ok(cond)) return -K_EINVAL;
    C = &g_cv[cond];
    if (C->qlen > 0) return -K_EBUSY;
    C->used = 0;
    C->qlen = 0;
    return 0;
}
