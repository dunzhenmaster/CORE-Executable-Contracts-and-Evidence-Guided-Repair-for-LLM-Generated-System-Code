#include "kernel.h"

/*
 * Deterministic cooperative kernel: all bookkeeping lives in fixed tables
 * below. No allocator, no threads, no signals.
 *
 * Thread functions are "steps": k_run() invokes one READY thread's function
 * once per step. A blocking call (k_lock_acquire, k_cond_wait, k_join) marks
 * the caller BLOCKED and returns K_PENDING; the function is expected to
 * return, and the kernel re-invokes it later. When the blocking operation has
 * completed, the re-executed call observes completion (lock already owned,
 * wait granted flag set, or join target exited) and returns 0.
 */

typedef struct {
    int in_use;
    k_thread_fn fn;
    void *arg;
    int state;          /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    long seq;           /* READY-since sequence: FIFO order, lower runs first */
    int wait_done;      /* a signaled k_cond_wait has been granted the lock */
    int wait_lock;      /* lock handle this thread waits on in k_cond_wait */
    int join_target;    /* tid this thread is blocked joining on, else -1 */
} k_thread_t;

typedef struct {
    int in_use;
    int owner;                          /* tid or K_HANDLE_NONE */
    int waiters[K_MAX_THREADS];         /* FIFO queue of blocked acquirers */
    int nwaiters;
} k_lock_t;

typedef struct {
    int in_use;
    int waiters[K_MAX_THREADS];         /* FIFO queue of blocked waiters */
    int nwaiters;
} k_cond_t;

static k_thread_t threads[K_MAX_THREADS];
static k_lock_t locks[K_MAX_LOCKS];
static k_cond_t conds[K_MAX_CONDS];
static int cur_tid = K_TID_NONE;
static long next_seq;

static int valid_tid(int tid)
{
    return tid >= 0 && tid < K_MAX_THREADS && threads[tid].in_use;
}

static int valid_lock(int lock)
{
    return lock >= 0 && lock < K_MAX_LOCKS && locks[lock].in_use;
}

static int valid_cond(int cond)
{
    return cond >= 0 && cond < K_MAX_CONDS && conds[cond].in_use;
}

/* Pick the READY thread with the smallest (seq, tid): FIFO, ties by tid. */
static int pick_ready(void)
{
    int best = K_TID_NONE;
    long best_seq = 0;
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].in_use && threads[i].state == K_READY) {
            if (best == K_TID_NONE ||
                threads[i].seq < best_seq ||
                (threads[i].seq == best_seq && i < best)) {
                best = i;
                best_seq = threads[i].seq;
            }
        }
    }
    return best;
}

static void wake_joiners(int tid)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].in_use && threads[i].state == K_BLOCKED &&
            threads[i].join_target == tid) {
            threads[i].join_target = K_TID_NONE;
            threads[i].state = K_READY;
            threads[i].seq = next_seq++;
        }
    }
}

/*
 * Hand the lock to the longest-waiting queued thread, if any. The new owner
 * becomes READY; its re-executed blocking call observes completion.
 */
static void lock_handoff(int lock)
{
    k_lock_t *l = &locks[lock];

    if (l->owner == K_HANDLE_NONE && l->nwaiters > 0) {
        int t = l->waiters[0];
        int i;

        for (i = 1; i < l->nwaiters; i++)
            l->waiters[i - 1] = l->waiters[i];
        l->nwaiters--;
        l->owner = t;
        if (valid_tid(t) && threads[t].state == K_BLOCKED) {
            threads[t].state = K_READY;
            threads[t].seq = next_seq++;
        }
    }
}

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        threads[i].in_use = 0;
        threads[i].fn = (k_thread_fn)0;
        threads[i].arg = (void *)0;
        threads[i].state = K_UNUSED;
        threads[i].seq = 0;
        threads[i].wait_done = 0;
        threads[i].wait_lock = K_HANDLE_NONE;
        threads[i].join_target = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].in_use = 0;
        locks[i].owner = K_HANDLE_NONE;
        locks[i].nwaiters = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        conds[i].in_use = 0;
        conds[i].nwaiters = 0;
    }
    cur_tid = K_TID_NONE;
    next_seq = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == (k_thread_fn)0)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (!threads[i].in_use || threads[i].state == K_EXITED) {
            threads[i].in_use = 1;
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].state = K_READY;
            threads[i].seq = next_seq++;
            threads[i].wait_done = 0;
            threads[i].wait_lock = K_HANDLE_NONE;
            threads[i].join_target = K_TID_NONE;
            return i;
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
    return cur_tid;
}

int k_run(int max_steps)
{
    int steps = 0;

    if (max_steps < 0)
        return -1;
    while (steps < max_steps) {
        int t = pick_ready();

        if (t == K_TID_NONE)
            break;
        cur_tid = t;
        threads[t].fn(threads[t].arg);
        cur_tid = K_TID_NONE;
        steps++;
        /* A thread that returned normally stays READY and goes to the back
         * of the queue; BLOCKED and EXITED threads are not requeued. */
        if (threads[t].state == K_READY)
            threads[t].seq = next_seq++;
    }
    return steps;
}

void k_yield(void)
{
    /* Returning from the step already requeues the caller at the back. */
}

void k_exit(void)
{
    if (cur_tid == K_TID_NONE || !valid_tid(cur_tid))
        return;
    threads[cur_tid].state = K_EXITED;
    wake_joiners(cur_tid);
}

int k_join(int tid)
{
    if (cur_tid == K_TID_NONE || !valid_tid(tid) || tid == cur_tid)
        return -K_EINVAL;
    if (threads[tid].state == K_EXITED)
        return 0;
    threads[cur_tid].state = K_BLOCKED;
    threads[cur_tid].join_target = tid;
    return K_PENDING;
}

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].in_use) {
            locks[i].in_use = 1;
            locks[i].owner = K_HANDLE_NONE;
            locks[i].nwaiters = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    k_lock_t *l;

    if (!valid_lock(lock) || cur_tid == K_TID_NONE)
        return -K_EINVAL;
    l = &locks[lock];
    if (l->owner == cur_tid)
        return 0; /* already owned: the retried call after a handoff */
    if (l->owner == K_HANDLE_NONE) {
        l->owner = cur_tid;
        return 0;
    }
    /* Held by another thread: queue up (once) and block. */
    if (threads[cur_tid].state != K_BLOCKED) {
        l->waiters[l->nwaiters++] = cur_tid;
        threads[cur_tid].state = K_BLOCKED;
    }
    return K_PENDING;
}

int k_lock_release(int lock)
{
    k_lock_t *l;

    if (!valid_lock(lock) || cur_tid == K_TID_NONE)
        return -K_EINVAL;
    l = &locks[lock];
    if (l->owner != cur_tid)
        return -K_EPERM;
    l->owner = K_HANDLE_NONE;
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!valid_lock(lock))
        return -K_EINVAL;
    if (locks[lock].owner != K_HANDLE_NONE || locks[lock].nwaiters > 0)
        return -K_EBUSY;
    locks[lock].in_use = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!valid_lock(lock))
        return K_TID_NONE;
    return locks[lock].owner;
}

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].in_use) {
            conds[i].in_use = 1;
            conds[i].nwaiters = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    k_cond_t *c;
    k_lock_t *l;

    if (!valid_cond(cond) || !valid_lock(lock) || cur_tid == K_TID_NONE)
        return -K_EINVAL;
    l = &locks[lock];
    if (l->owner != cur_tid)
        return -K_EINVAL;
    if (threads[cur_tid].wait_done) {
        /* The wait was granted while we were blocked: the lock is owned
         * again and the wait completes. */
        threads[cur_tid].wait_done = 0;
        threads[cur_tid].wait_lock = K_HANDLE_NONE;
        return 0;
    }
    c = &conds[cond];
    c->waiters[c->nwaiters++] = cur_tid;
    threads[cur_tid].wait_lock = lock;
    /* Release the lock as part of blocking. */
    l->owner = K_HANDLE_NONE;
    lock_handoff(lock);
    threads[cur_tid].state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    k_cond_t *c;
    k_lock_t *l;
    int t;
    int i;

    if (!valid_cond(cond))
        return -K_EINVAL;
    c = &conds[cond];
    if (c->nwaiters == 0)
        return 0;
    if (!valid_lock(threads[c->waiters[0]].wait_lock))
        return -K_EINVAL;
    /* Longest-waiting waiter moves to the front of its lock's queue. */
    t = c->waiters[0];
    for (i = 1; i < c->nwaiters; i++)
        c->waiters[i - 1] = c->waiters[i];
    c->nwaiters--;
    l = &locks[threads[t].wait_lock];
    /* insert at front */
    for (i = l->nwaiters; i > 0; i--)
        l->waiters[i] = l->waiters[i - 1];
    l->waiters[0] = t;
    l->nwaiters++;
    threads[t].wait_done = 1;
    return 0;
}

int k_cond_broadcast(int cond)
{
    k_cond_t *c;
    int i;

    if (!valid_cond(cond))
        return -K_EINVAL;
    c = &conds[cond];
    /* Wake every waiter, in FIFO order, ahead of any thread that is merely
     * READY. Pop from the back of the cond queue and insert at the front
     * of each waiter's lock queue, so the original first waiter ends up
     * at the front of the lock queue. */
    while (c->nwaiters > 0) {
        k_lock_t *l;
        int t = c->waiters[c->nwaiters - 1];

        c->nwaiters--;
        if (!valid_lock(threads[t].wait_lock))
            return -K_EINVAL;
        l = &locks[threads[t].wait_lock];
        for (i = l->nwaiters; i > 0; i--)
            l->waiters[i] = l->waiters[i - 1];
        l->waiters[0] = t;
        l->nwaiters++;
        threads[t].wait_done = 1;
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!valid_cond(cond))
        return -K_EINVAL;
    if (conds[cond].nwaiters > 0)
        return -K_EBUSY;
    conds[cond].in_use = 0;
    return 0;
}
