/*
 * kernel.c -- deterministic cooperative kernel.
 *
 * Design overview
 * ---------------
 * Every object lives in a fixed table (threads, locks, conds).  A thread is a
 * state machine driven by the caller through k_run(): one step == one
 * invocation of a READY thread's function.
 *
 * Scheduling is FIFO by "ready age": each time a thread becomes READY it is
 * stamped with a monotonically increasing sequence number; the READY thread
 * with the smallest stamp runs next (ties broken by the lower tid).  A thread
 * that returns from its function or calls k_yield() is re-stamped, i.e. sent
 * to the back of the queue.
 *
 * Blocking calls return K_PENDING after marking the thread BLOCKED.  They are
 * idempotent: the blocked thread records what it is waiting for in wait_kind /
 * wait_obj / wait_lock, and when the kernel later re-invokes it the same call
 * is "retried" and either completes (0) or blocks again (K_PENDING).
 *
 * Lock handoff is direct: k_lock_release() pops the longest-waiting queued
 * thread and makes it the owner immediately (the thread is also made READY) --
 * so a merely READY thread can never overtake it, since it will find the lock
 * owned and queue up.
 *
 * k_cond_signal() moves the longest-waiting cond waiter to the FRONT of the
 * associated lock's queue and makes it READY; k_cond_broadcast() does the same
 * for every waiter, preserving their FIFO order.  The woken waiter keeps its
 * WAIT_COND record, so when it runs again k_cond_wait() returns 0 as soon as
 * the lock has been handed to it (and re-blocks meanwhile).
 */

#include "kernel.h"

/* Per-thread record of a pending blocking call. */
#define WAIT_NONE 0
#define WAIT_LOCK 1
#define WAIT_COND 2
#define WAIT_JOIN 3

typedef struct {
    int          state;      /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn  fn;
    void        *arg;
    unsigned long seq;       /* READY age stamp (smaller == older)         */
    int          wait_kind;  /* WAIT_*                                     */
    int          wait_obj;   /* lock handle / cond handle / target tid     */
    int          wait_lock;  /* for WAIT_COND: the lock to reacquire       */
} kthread_t;

typedef struct {
    int used;
    int owner;
    int nwait;
    int waiters[K_MAX_THREADS];   /* FIFO */
} klock_t;

typedef struct {
    int used;
    int nwait;
    int waiters[K_MAX_THREADS];   /* FIFO */
} kcond_t;

static kthread_t     threads[K_MAX_THREADS];
static klock_t       locks[K_MAX_LOCKS];
static kcond_t       conds[K_MAX_CONDS];
static unsigned long seq_counter;
static int           current_tid = K_TID_NONE;

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static int lock_valid(int l)
{
    return l >= 0 && l < K_MAX_LOCKS && locks[l].used;
}

static int cond_valid(int c)
{
    return c >= 0 && c < K_MAX_CONDS && conds[c].used;
}

/* Make a thread runnable again, stamped at the back of the READY queue. */
static void wake_thread(int tid)
{
    threads[tid].state = K_READY;
    threads[tid].seq   = seq_counter++;
}

static void lock_push_back(int l, int tid)
{
    locks[l].waiters[locks[l].nwait++] = tid;
}

static void lock_push_front(int l, int tid)
{
    int i;
    for (i = locks[l].nwait; i > 0; i--)
        locks[l].waiters[i] = locks[l].waiters[i - 1];
    locks[l].waiters[0] = tid;
    locks[l].nwait++;
}

static int lock_take_front(int l)
{
    int tid = locks[l].waiters[0];
    int i;
    for (i = 1; i < locks[l].nwait; i++)
        locks[l].waiters[i - 1] = locks[l].waiters[i];
    locks[l].nwait--;
    return tid;
}

static void cond_push_back(int c, int tid)
{
    conds[c].waiters[conds[c].nwait++] = tid;
}

static int cond_take_front(int c)
{
    int tid = conds[c].waiters[0];
    int i;
    for (i = 1; i < conds[c].nwait; i++)
        conds[c].waiters[i - 1] = conds[c].waiters[i];
    conds[c].nwait--;
    return tid;
}

/* Hand the lock to the longest-waiting queued thread, or free it. */
static void lock_handoff(int l)
{
    if (locks[l].nwait > 0) {
        int w = lock_take_front(l);
        locks[l].owner = w;
        wake_thread(w);
    } else {
        locks[l].owner = K_TID_NONE;
    }
}

/* Pick the READY thread that has been READY longest (ties: lower tid). */
static int pick_next(void)
{
    int best = K_TID_NONE;
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state != K_READY)
            continue;
        if (best == K_TID_NONE ||
            threads[i].seq < threads[best].seq ||
            (threads[i].seq == threads[best].seq && i < best))
            best = i;
    }
    return best;
}

/* ------------------------------------------------------------------ */
/* kernel API                                                          */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    int i, j;

    for (i = 0; i < K_MAX_THREADS; i++) {
        threads[i].state     = K_UNUSED;
        threads[i].fn        = NULL;
        threads[i].arg       = NULL;
        threads[i].seq       = 0;
        threads[i].wait_kind = WAIT_NONE;
        threads[i].wait_obj  = K_HANDLE_NONE;
        threads[i].wait_lock = K_HANDLE_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].used  = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].nwait = 0;
        for (j = 0; j < K_MAX_THREADS; j++)
            locks[i].waiters[j] = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        conds[i].used  = 0;
        conds[i].nwait = 0;
        for (j = 0; j < K_MAX_THREADS; j++)
            conds[i].waiters[j] = K_TID_NONE;
    }
    seq_counter = 0;
    current_tid = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;
    if (fn == NULL)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i].state     = K_READY;
            threads[i].fn        = fn;
            threads[i].arg       = arg;
            threads[i].wait_kind = WAIT_NONE;
            threads[i].wait_obj  = K_HANDLE_NONE;
            threads[i].wait_lock = K_HANDLE_NONE;
            threads[i].seq       = seq_counter++;
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return threads[tid].state;
}

int k_current(void)
{
    return current_tid;
}

int k_run(int max_steps)
{
    int count = 0;

    if (max_steps < 0)
        return -1;

    while (count < max_steps) {
        int tid = pick_next();
        k_thread_fn fn;
        void *arg;

        if (tid == K_TID_NONE)
            break;                      /* nobody runnable: stop */

        fn  = threads[tid].fn;
        arg = threads[tid].arg;

        current_tid = tid;
        fn(arg);
        current_tid = K_TID_NONE;

        /* Returning from the step (or yielding) sends the thread to the
         * back of the READY queue. */
        if (threads[tid].state == K_READY)
            threads[tid].seq = seq_counter++;

        count++;
    }
    return count;
}

void k_yield(void)
{
    int cur = current_tid;
    if (cur == K_TID_NONE)
        return;
    if (threads[cur].state == K_READY)
        threads[cur].seq = seq_counter++;
}

void k_exit(void)
{
    int cur = current_tid;
    int i;

    if (cur == K_TID_NONE)
        return;

    threads[cur].state     = K_EXITED;
    threads[cur].wait_kind = WAIT_NONE;
    threads[cur].wait_obj  = K_HANDLE_NONE;

    /* Release everyone blocked in k_join() on this thread. */
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_BLOCKED &&
            threads[i].wait_kind == WAIT_JOIN &&
            threads[i].wait_obj == cur)
            wake_thread(i);
    }
}

int k_join(int tid)
{
    int cur = current_tid;

    if (cur == K_TID_NONE)
        return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS || tid == cur)
        return -K_EINVAL;

    /* Retry of a pending join: the target has exited. */
    if (threads[cur].wait_kind == WAIT_JOIN && threads[cur].wait_obj == tid) {
        threads[cur].wait_kind = WAIT_NONE;
        threads[cur].wait_obj  = K_HANDLE_NONE;
        return 0;
    }

    if (threads[tid].state == K_EXITED)
        return 0;
    if (threads[tid].state == K_UNUSED)
        return -K_EINVAL;

    threads[cur].wait_kind = WAIT_JOIN;
    threads[cur].wait_obj  = tid;
    threads[cur].state     = K_BLOCKED;
    return K_PENDING;
}

/* ---------------------------- locks ------------------------------- */

int k_lock_create(void)
{
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].used) {
            locks[i].used  = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].nwait = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int cur = current_tid;

    if (!lock_valid(lock))
        return -K_EINVAL;
    if (cur == K_TID_NONE)
        return -K_EINVAL;

    /* Retry of a pending acquire. */
    if (threads[cur].wait_kind == WAIT_LOCK && threads[cur].wait_obj == lock) {
        if (locks[lock].owner == cur) {
            threads[cur].wait_kind = WAIT_NONE;
            threads[cur].wait_obj  = K_HANDLE_NONE;
            return 0;
        }
        threads[cur].state = K_BLOCKED;
        return K_PENDING;
    }

    if (locks[lock].owner == cur)
        return 0;                       /* already ours */

    if (locks[lock].owner == K_TID_NONE && locks[lock].nwait == 0) {
        locks[lock].owner = cur;
        return 0;
    }

    lock_push_back(lock, cur);
    threads[cur].wait_kind = WAIT_LOCK;
    threads[cur].wait_obj  = lock;
    threads[cur].state     = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int cur = current_tid;

    if (!lock_valid(lock))
        return -K_EINVAL;
    if (cur == K_TID_NONE || locks[lock].owner != cur)
        return -K_EPERM;

    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].nwait > 0)
        return -K_EBUSY;

    locks[lock].used  = 0;
    locks[lock].owner = K_TID_NONE;
    locks[lock].nwait = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return locks[lock].owner;
}

/* ------------------------ condition variables --------------------- */

int k_cond_create(void)
{
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].used) {
            conds[i].used  = 1;
            conds[i].nwait = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int cur = current_tid;

    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;
    if (cur == K_TID_NONE)
        return -K_EINVAL;

    /* Retry of a pending wait on this condition. */
    if (threads[cur].wait_kind == WAIT_COND && threads[cur].wait_obj == cond) {
        int l = threads[cur].wait_lock;

        if (l >= 0 && l < K_MAX_LOCKS && locks[l].used && locks[l].owner == cur) {
            threads[cur].wait_kind = WAIT_NONE;
            threads[cur].wait_obj  = K_HANDLE_NONE;
            return 0;                   /* woken: lock already ours */
        }
        /* Not our turn for the lock yet: stay queued and block again. */
        threads[cur].state = K_BLOCKED;
        return K_PENDING;
    }

    /* Fresh call: the caller must own the lock. */
    if (locks[lock].owner != cur)
        return -K_EINVAL;

    /* Release the lock (direct handoff to the next waiter, if any) and
     * queue up on the condition. */
    lock_handoff(lock);

    cond_push_back(cond, cur);
    threads[cur].wait_kind = WAIT_COND;
    threads[cur].wait_obj  = cond;
    threads[cur].wait_lock = lock;
    threads[cur].state     = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int w, l;

    if (!cond_valid(cond) || conds[cond].nwait == 0)
        return 0;

    w = cond_take_front(cond);
    l = threads[w].wait_lock;

    /* Front of the lock queue: it gets the lock as soon as it is released. */
    if (l >= 0 && l < K_MAX_LOCKS && locks[l].used)
        lock_push_front(l, w);

    wake_thread(w);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int n, i;
    int woken[K_MAX_THREADS];

    if (!cond_valid(cond) || conds[cond].nwait == 0)
        return 0;

    n = conds[cond].nwait;
    for (i = 0; i < n; i++)
        woken[i] = conds[cond].waiters[i];
    conds[cond].nwait = 0;

    /* Push in reverse so the FIFO order is preserved at the queue front. */
    for (i = n - 1; i >= 0; i--) {
        int l = threads[woken[i]].wait_lock;
        if (l >= 0 && l < K_MAX_LOCKS && locks[l].used)
            lock_push_front(l, woken[i]);
    }
    for (i = 0; i < n; i++)
        wake_thread(woken[i]);

    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (conds[cond].nwait > 0)
        return -K_EBUSY;

    conds[cond].used  = 0;
    conds[cond].nwait = 0;
    return 0;
}
