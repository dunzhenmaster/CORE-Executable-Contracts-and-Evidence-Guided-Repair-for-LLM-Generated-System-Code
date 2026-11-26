#include "kernel.h"

#include <string.h>

/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in fixed tables below; there is no system allocator,
 * no real thread, no signal.  The caller drives execution with k_run(), one
 * READY thread per step.  Blocking calls return K_PENDING and the thread is
 * re-invoked later; on the re-invocation the call is retried and then either
 * completes (returns 0) or blocks again.
 *
 * READY ordering: each thread carries a "ready tick"; the runnable thread
 * with the smallest tick runs next, ties broken by the lower tid.  A thread
 * that returns from its function, or yields, gets a fresh (larger) tick,
 * i.e. goes to the back of the queue.  Threads woken together by k_exit are
 * ticked in join (FIFO) order so that they run in the order they joined.
 */

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    long tick;     /* ready-order ticket; meaningful while K_READY */
    int cw_cond;   /* cond of an outstanding k_cond_wait, or -1 */
    int cw_lock;   /* lock of that outstanding k_cond_wait, or -1 */
} thread_t;

typedef struct {
    int used;
    int owner;                  /* tid or K_TID_NONE */
    int q[K_MAX_THREADS];       /* FIFO wait queue of blocked tids */
    int qn;
} lock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];       /* FIFO wait queue of blocked tids */
    int qn;
} cond_t;

static thread_t threads[K_MAX_THREADS];
static lock_t locks[K_MAX_LOCKS];
static cond_t conds[K_MAX_CONDS];
/* joiners[t] = FIFO list of tids blocked in k_join(t). */
static int joiners[K_MAX_THREADS][K_MAX_THREADS];
static int join_n[K_MAX_THREADS];

static int current_tid;         /* K_TID_NONE outside a step */
static long tick_gen;

static int valid_tid(int t)  { return t >= 0 && t < K_MAX_THREADS; }
static int valid_lock(int l) { return l >= 0 && l < K_MAX_LOCKS; }
static int valid_cond(int c) { return c >= 0 && c < K_MAX_CONDS; }

/* Transition a thread to READY with a fresh ticket (back of the queue). */
static void make_ready(int t)
{
    threads[t].state = K_READY;
    threads[t].tick = ++tick_gen;
}

/* Hand lock ownership to the longest-waiting queued thread, if any. */
static void lock_handover(int l)
{
    if (locks[l].qn > 0) {
        int t = locks[l].q[0];
        memmove(&locks[l].q[0], &locks[l].q[1],
                (size_t)(locks[l].qn - 1) * sizeof(int));
        locks[l].qn--;
        locks[l].owner = t;
        make_ready(t);          /* woken owner is READY and holds the lock */
    } else {
        locks[l].owner = K_TID_NONE;
    }
}

/* Insert a blocked thread at the front of a lock's wait queue. */
static void lock_push_front(int l, int t)
{
    if (locks[l].qn >= K_MAX_THREADS)
        return;
    memmove(&locks[l].q[1], &locks[l].q[0],
            (size_t)locks[l].qn * sizeof(int));
    locks[l].q[0] = t;
    locks[l].qn++;
}

void k_init(void)
{
    memset(threads, 0, sizeof(threads));
    memset(locks, 0, sizeof(locks));
    memset(conds, 0, sizeof(conds));
    memset(joiners, 0, sizeof(joiners));
    memset(join_n, 0, sizeof(join_n));
    for (int t = 0; t < K_MAX_THREADS; t++) {
        threads[t].state = K_UNUSED;
        threads[t].cw_cond = -1;
        threads[t].cw_lock = -1;
    }
    for (int l = 0; l < K_MAX_LOCKS; l++)
        locks[l].owner = K_TID_NONE;
    current_tid = K_TID_NONE;
    tick_gen = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    if (fn == NULL)
        return K_TID_NONE;
    for (int t = 0; t < K_MAX_THREADS; t++) {
        if (threads[t].state == K_UNUSED) {
            threads[t].fn = fn;
            threads[t].arg = arg;
            threads[t].cw_cond = -1;
            threads[t].cw_lock = -1;
            join_n[t] = 0;
            make_ready(t);
            return t;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (!valid_tid(tid))
        return K_UNUSED;
    return threads[tid].state;
}

int k_current(void)
{
    return current_tid;
}

int k_run(int max_steps)
{
    if (max_steps < 0)
        return -1;
    int steps = 0;
    while (steps < max_steps) {
        int best = K_TID_NONE;
        for (int t = 0; t < K_MAX_THREADS; t++) {
            if (threads[t].state != K_READY)
                continue;
            if (best == K_TID_NONE ||
                threads[t].tick < threads[best].tick ||
                (threads[t].tick == threads[best].tick && t < best))
                best = t;
        }
        if (best == K_TID_NONE)
            break;
        current_tid = best;
        threads[best].fn(threads[best].arg);
        current_tid = K_TID_NONE;
        steps++;
        if (threads[best].state == K_READY)
            threads[best].tick = ++tick_gen;   /* back of the queue */
    }
    return steps;
}

void k_yield(void)
{
    if (current_tid == K_TID_NONE)
        return;
    if (threads[current_tid].state != K_READY)
        return;
    threads[current_tid].tick = ++tick_gen;
}

void k_exit(void)
{
    if (current_tid == K_TID_NONE)
        return;
    if (threads[current_tid].state != K_READY)
        return;
    threads[current_tid].state = K_EXITED;
    /* Wake every thread blocked in k_join(this tid), in join order. */
    int tgt = current_tid;
    for (int i = 0; i < join_n[tgt]; i++) {
        int w = joiners[tgt][i];
        if (threads[w].state == K_BLOCKED)
            make_ready(w);
    }
    join_n[tgt] = 0;
}

int k_join(int tid)
{
    if (!valid_tid(tid) || tid == current_tid)
        return -K_EINVAL;
    if (threads[tid].state == K_UNUSED)
        return -K_EINVAL;       /* never-spawned slot: nothing to join */
    if (current_tid == K_TID_NONE)      /* outside a step (contract 14) */
        return -K_EINVAL;
    if (threads[tid].state == K_EXITED)
        return 0;
    if (join_n[tid] < K_MAX_THREADS)
        joiners[tid][join_n[tid]++] = current_tid;
    threads[current_tid].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void)
{
    for (int l = 0; l < K_MAX_LOCKS; l++) {
        if (!locks[l].used) {
            locks[l].used = 1;
            locks[l].owner = K_TID_NONE;
            locks[l].qn = 0;
            return l;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int l)
{
    if (!valid_lock(l) || !locks[l].used)
        return -K_EINVAL;
    if (current_tid == K_TID_NONE)
        return -K_EINVAL;
    int t = current_tid;
    if (locks[l].owner == t)
        return 0;               /* retry after a direct handover */
    if (locks[l].owner == K_TID_NONE && locks[l].qn == 0) {
        locks[l].owner = t;     /* free: take it, but never jump the queue */
        return 0;
    }
    int i;
    for (i = 0; i < locks[l].qn; i++)   /* do not enqueue twice */
        if (locks[l].q[i] == t)
            break;
    if (i == locks[l].qn && locks[l].qn < K_MAX_THREADS)
        locks[l].q[locks[l].qn++] = t;
    threads[t].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int l)
{
    if (!valid_lock(l) || !locks[l].used)
        return -K_EINVAL;
    if (current_tid == K_TID_NONE)
        return -K_EINVAL;
    if (locks[l].owner != current_tid)
        return -K_EPERM;        /* not owner: released or never held */
    lock_handover(l);
    return 0;
}

int k_lock_destroy(int l)
{
    if (!valid_lock(l) || !locks[l].used)
        return -K_EINVAL;
    if (locks[l].owner != K_TID_NONE || locks[l].qn > 0)
        return -K_EBUSY;
    locks[l].used = 0;
    return 0;
}

int k_lock_owner(int l)
{
    if (!valid_lock(l) || !locks[l].used)
        return K_TID_NONE;
    return locks[l].owner;
}

int k_cond_create(void)
{
    for (int c = 0; c < K_MAX_CONDS; c++) {
        if (!conds[c].used) {
            conds[c].used = 1;
            conds[c].qn = 0;
            return c;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int c, int l)
{
    if (!valid_cond(c) || !conds[c].used ||
        !valid_lock(l) || !locks[l].used)
        return -K_EINVAL;
    if (current_tid == K_TID_NONE)
        return -K_EINVAL;
    int t = current_tid;
    if (threads[t].cw_cond != -1) {
        /* Re-invoked after being woken and handed the lock: done. */
        threads[t].cw_cond = -1;
        threads[t].cw_lock = -1;
        return 0;
    }
    if (locks[l].owner != t)
        return -K_EINVAL;       /* caller must hold the lock */
    if (conds[c].qn < K_MAX_THREADS)
        conds[c].q[conds[c].qn++] = t;
    threads[t].cw_cond = c;
    threads[t].cw_lock = l;
    lock_handover(l);           /* release per the lock handover rule */
    threads[t].state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int c)
{
    if (!valid_cond(c) || !conds[c].used)
        return -K_EINVAL;
    if (conds[c].qn == 0)
        return 0;               /* no waiters: not remembered */
    int w = conds[c].q[0];
    memmove(&conds[c].q[0], &conds[c].q[1],
            (size_t)(conds[c].qn - 1) * sizeof(int));
    conds[c].qn--;
    int l = threads[w].cw_lock;
    lock_push_front(l, w);      /* stays BLOCKED until it holds the lock */
    if (locks[l].owner == K_TID_NONE)
        lock_handover(l);
    return 0;
}

int k_cond_broadcast(int c)
{
    if (!valid_cond(c) || !conds[c].used)
        return -K_EINVAL;
    int n = conds[c].qn;
    if (n == 0)
        return 0;
    int ws[K_MAX_THREADS];
    for (int i = 0; i < n; i++)
        ws[i] = conds[c].q[i];
    conds[c].qn = 0;
    /* Insert from newest to oldest so the FIFO order lands at the front. */
    int touched[K_MAX_LOCKS];
    memset(touched, 0, sizeof(touched));
    for (int i = n - 1; i >= 0; i--) {
        int l = threads[ws[i]].cw_lock;
        lock_push_front(l, ws[i]);
        touched[l] = 1;
    }
    /* With a free lock only the front (longest-waiting) waiter acquires. */
    for (int l = 0; l < K_MAX_LOCKS; l++)
        if (touched[l] && locks[l].owner == K_TID_NONE)
            lock_handover(l);
    return 0;
}

int k_cond_destroy(int c)
{
    if (!valid_cond(c) || !conds[c].used)
        return -K_EINVAL;
    if (conds[c].qn > 0)
        return -K_EBUSY;
    conds[c].used = 0;
    return 0;
}
