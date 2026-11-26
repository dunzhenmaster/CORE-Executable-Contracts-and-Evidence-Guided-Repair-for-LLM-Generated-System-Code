/*
 * kernel.c - deterministic cooperative kernel.
 *
 * No real concurrency, no allocator, no threads, no signals.  All state lives
 * in fixed tables declared here.
 *
 * Scheduler model (see kernel.h):
 *   - Every thread is UNUSED, READY, BLOCKED or EXITED.
 *   - READY threads sit in a single FIFO queue (the "READY queue"); the head is
 *     the thread that has been READY the longest, which is the one that runs
 *     next.  A thread entering the READY queue is appended at the tail, so the
 *     queue order *is* the age order (and, for equal entries, the enqueue order
 *     already reflects the lower-tid tie-break).
 *   - k_run() pops one READY thread, invokes its function once (one step) and,
 *     if the function simply returned, appends the thread back at the tail.  A
 *     thread that blocked or exited is not re-appended.
 *
 * Blocking protocol:
 *   - A blocking call that cannot complete records *what* the caller waits on
 *     (wait_kind/wait_obj/wait_lock) and returns K_PENDING.  The kernel later
 *     makes the thread READY and sets `resumed`; when the thread is invoked
 *     again and retries the same call, the call sees `resumed` and returns 0.
 *
 * Lock handoff:
 *   - release() clears the owner and hands the lock directly to the
 *     longest-waiting queued thread (if any): that thread becomes the owner and
 *     is made READY.  Because ownership is assigned eagerly, a merely-READY
 *     thread that calls acquire() sees the lock as taken and must queue.
 *
 * Condition variables:
 *   - wait() (called by the lock owner) queues the caller on the condition and
 *     then releases the lock, handing it to the next lock waiter.
 *   - signal() moves the longest-waiting condition waiter to the *front* of its
 *     lock's wait queue; broadcast() does so for every waiter, preserving FIFO
 *     order.  A moved waiter stays blocked until it actually receives the lock,
 *     at which point it becomes READY and its wait() returns 0 with the lock
 *     held.
 */

#include "kernel.h"

enum {
    WK_NONE = 0,
    WK_LOCK = 1,
    WK_COND = 2,
    WK_JOIN = 3
};

typedef struct {
    int state;          /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED            */
    k_thread_fn fn;
    void *arg;
    int next;           /* link used while in the READY queue or a wait queue    */
    int wait_kind;      /* WK_*: how the current blocking call is to resume      */
    int wait_obj;       /* lock handle / cond handle / joined tid                */
    int wait_lock;      /* lock handle to reacquire after a cond wait            */
    int resumed;        /* 1 => the pending blocking call now completes          */
} kthread;

typedef struct {
    int state;          /* 0 unused, 1 in use                                   */
    int owner;          /* tid of the owner, or K_TID_NONE                      */
    int wait_head;      /* FIFO of threads blocked on acquire                    */
    int wait_tail;
} klock;

typedef struct {
    int state;          /* 0 unused, 1 in use                                   */
    int wait_head;      /* FIFO of threads blocked in wait()                     */
    int wait_tail;
} kcond;

static kthread threads[K_MAX_THREADS];
static klock   locks[K_MAX_LOCKS];
static kcond   conds[K_MAX_CONDS];

static int ready_head = K_TID_NONE;
static int ready_tail = K_TID_NONE;
static int cur_tid    = K_TID_NONE;

/* ------------------------------------------------------------------ */
/* queue helpers                                                       */
/* ------------------------------------------------------------------ */

static void ready_push(int t)
{
    threads[t].next = K_TID_NONE;
    if (ready_tail == K_TID_NONE) {
        ready_head = ready_tail = t;
    } else {
        threads[ready_tail].next = t;
        ready_tail = t;
    }
}

static int ready_pop(void)
{
    int t = ready_head;
    if (t == K_TID_NONE)
        return K_TID_NONE;
    ready_head = threads[t].next;
    if (ready_head == K_TID_NONE)
        ready_tail = K_TID_NONE;
    threads[t].next = K_TID_NONE;
    return t;
}

static void wq_push(int *head, int *tail, int t)
{
    threads[t].next = K_TID_NONE;
    if (*tail == K_TID_NONE) {
        *head = *tail = t;
    } else {
        threads[*tail].next = t;
        *tail = t;
    }
}

static void wq_push_front(int *head, int *tail, int t)
{
    threads[t].next = *head;
    if (*head == K_TID_NONE)
        *tail = t;
    *head = t;
}

static int wq_pop(int *head, int *tail)
{
    int t = *head;
    if (t == K_TID_NONE)
        return K_TID_NONE;
    *head = threads[t].next;
    if (*head == K_TID_NONE)
        *tail = K_TID_NONE;
    threads[t].next = K_TID_NONE;
    return t;
}

/*
 * If the lock is free and someone is queued, hand it to the longest waiter and
 * make that thread READY.  The waiter keeps its original wait_kind, so a
 * condition waiter resumes its wait() and a lock waiter resumes its acquire().
 */
static void lock_grant(int lk)
{
    int w;

    if (locks[lk].owner != K_TID_NONE)
        return;
    w = wq_pop(&locks[lk].wait_head, &locks[lk].wait_tail);
    if (w == K_TID_NONE)
        return;
    locks[lk].owner = w;
    threads[w].resumed = 1;
    threads[w].state = K_READY;
    ready_push(w);
}

/* ------------------------------------------------------------------ */
/* lifecycle                                                           */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        threads[i].state = K_UNUSED;
        threads[i].fn = 0;
        threads[i].arg = 0;
        threads[i].next = K_TID_NONE;
        threads[i].wait_kind = WK_NONE;
        threads[i].wait_obj = K_TID_NONE;
        threads[i].wait_lock = K_TID_NONE;
        threads[i].resumed = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].state = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].wait_head = K_TID_NONE;
        locks[i].wait_tail = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        conds[i].state = 0;
        conds[i].wait_head = K_TID_NONE;
        conds[i].wait_tail = K_TID_NONE;
    }
    ready_head = ready_tail = K_TID_NONE;
    cur_tid = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == 0)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].next = K_TID_NONE;
            threads[i].wait_kind = WK_NONE;
            threads[i].wait_obj = K_TID_NONE;
            threads[i].wait_lock = K_TID_NONE;
            threads[i].resumed = 0;
            threads[i].state = K_READY;
            ready_push(i);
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
    return cur_tid;
}

int k_run(int max_steps)
{
    int count = 0;
    int t;

    if (max_steps < 0)
        return -1;

    while (count < max_steps) {
        t = ready_pop();
        if (t == K_TID_NONE)
            break;
        if (threads[t].state != K_READY) {
            /* Defensive: never invoke a thread that is not READY. */
            continue;
        }
        cur_tid = t;
        threads[t].fn(threads[t].arg);
        cur_tid = K_TID_NONE;
        if (threads[t].state == K_READY)
            ready_push(t);
        count++;
    }
    return count;
}

void k_yield(void)
{
    /*
     * The caller keeps running until its function returns; whether it yielded or
     * simply returned, it goes to the back of the READY queue, so no state must
     * change here.
     */
}

void k_exit(void)
{
    int t = cur_tid;
    int j;

    if (t == K_TID_NONE)
        return;

    threads[t].state = K_EXITED;
    threads[t].wait_kind = WK_NONE;
    threads[t].wait_obj = K_TID_NONE;
    threads[t].resumed = 0;

    /* Wake every thread joining this one. */
    for (j = 0; j < K_MAX_THREADS; j++) {
        if (threads[j].state == K_BLOCKED &&
            threads[j].wait_kind == WK_JOIN &&
            threads[j].wait_obj == t) {
            threads[j].resumed = 1;
            threads[j].state = K_READY;
            ready_push(j);
        }
    }
}

int k_join(int tid)
{
    int t = cur_tid;

    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;

    /* Continuation of a previously blocked join. */
    if (t != K_TID_NONE && threads[t].resumed &&
        threads[t].wait_kind == WK_JOIN && threads[t].wait_obj == tid) {
        threads[t].resumed = 0;
        threads[t].wait_kind = WK_NONE;
        return 0;
    }

    if (t != K_TID_NONE && tid == t)
        return -K_EINVAL;
    if (threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (threads[tid].state == K_EXITED)
        return 0;
    if (t == K_TID_NONE)
        return -K_EINVAL;

    threads[t].state = K_BLOCKED;
    threads[t].wait_kind = WK_JOIN;
    threads[t].wait_obj = tid;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].state) {
            locks[i].state = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].wait_head = K_TID_NONE;
            locks[i].wait_tail = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int t = cur_tid;

    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].state)
        return -K_EINVAL;
    if (t == K_TID_NONE)
        return -K_EINVAL;

    /* Continuation of a previously blocked acquire: the lock is now ours. */
    if (threads[t].resumed && threads[t].wait_kind == WK_LOCK &&
        threads[t].wait_obj == lock) {
        threads[t].resumed = 0;
        threads[t].wait_kind = WK_NONE;
        return 0;
    }

    if (locks[lock].owner == t)
        return 0;

    if (locks[lock].owner == K_TID_NONE) {
        locks[lock].owner = t;
        return 0;
    }

    threads[t].state = K_BLOCKED;
    threads[t].wait_kind = WK_LOCK;
    threads[t].wait_obj = lock;
    wq_push(&locks[lock].wait_head, &locks[lock].wait_tail, t);
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int t = cur_tid;

    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].state)
        return -K_EINVAL;
    if (locks[lock].owner == K_TID_NONE || locks[lock].owner != t)
        return -K_EPERM;

    locks[lock].owner = K_TID_NONE;
    lock_grant(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].state)
        return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].wait_head != K_TID_NONE)
        return -K_EBUSY;
    locks[lock].state = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].state)
        return K_TID_NONE;
    return locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].state) {
            conds[i].state = 1;
            conds[i].wait_head = K_TID_NONE;
            conds[i].wait_tail = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int t = cur_tid;

    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].state)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].state)
        return -K_EINVAL;
    if (t == K_TID_NONE)
        return -K_EINVAL;

    /* Continuation: we were signalled and now hold the lock again. */
    if (threads[t].resumed && threads[t].wait_kind == WK_COND &&
        threads[t].wait_obj == cond && threads[t].wait_lock == lock) {
        threads[t].resumed = 0;
        threads[t].wait_kind = WK_NONE;
        return 0;
    }

    if (locks[lock].owner != t)
        return -K_EINVAL;

    /* Queue on the condition, then release the lock. */
    threads[t].state = K_BLOCKED;
    threads[t].wait_kind = WK_COND;
    threads[t].wait_obj = cond;
    threads[t].wait_lock = lock;
    wq_push(&conds[cond].wait_head, &conds[cond].wait_tail, t);

    locks[lock].owner = K_TID_NONE;
    lock_grant(lock);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int w;

    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].state)
        return 0;

    w = wq_pop(&conds[cond].wait_head, &conds[cond].wait_tail);
    if (w == K_TID_NONE)
        return 0;

    /* Move the longest waiter to the front of its lock's queue. */
    if (threads[w].wait_lock >= 0 && threads[w].wait_lock < K_MAX_LOCKS &&
        locks[threads[w].wait_lock].state) {
        int lk = threads[w].wait_lock;
        wq_push_front(&locks[lk].wait_head, &locks[lk].wait_tail, w);
        lock_grant(lk);
    }
    return 0;
}

int k_cond_broadcast(int cond)
{
    int w, node, rev;
    int lks[K_MAX_CONDS];
    int nl = 0;
    int k;

    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].state)
        return 0;

    w = conds[cond].wait_head;
    if (w == K_TID_NONE)
        return 0;

    /* Reverse the condition's FIFO list so that prepending each waiter to its
     * lock's queue restores the original FIFO order in front of existing
     * lock waiters. */
    rev = K_TID_NONE;
    while (w != K_TID_NONE) {
        int nx = threads[w].next;
        threads[w].next = rev;
        rev = w;
        w = nx;
    }
    conds[cond].wait_head = K_TID_NONE;
    conds[cond].wait_tail = K_TID_NONE;

    node = rev;
    while (node != K_TID_NONE) {
        int nx = threads[node].next;
        int lk = threads[node].wait_lock;
        threads[node].next = K_TID_NONE;
        if (lk >= 0 && lk < K_MAX_LOCKS && locks[lk].state) {
            int seen = 0;
            for (k = 0; k < nl; k++)
                if (lks[k] == lk) { seen = 1; break; }
            if (!seen && nl < K_MAX_CONDS)
                lks[nl++] = lk;
            wq_push_front(&locks[lk].wait_head, &locks[lk].wait_tail, node);
        }
        node = nx;
    }

    for (k = 0; k < nl; k++)
        lock_grant(lks[k]);
    return 0;
}

int k_cond_destroy(int cond)
{
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].state)
        return -K_EINVAL;
    if (conds[cond].wait_head != K_TID_NONE)
        return -K_EBUSY;
    conds[cond].state = 0;
    return 0;
}
