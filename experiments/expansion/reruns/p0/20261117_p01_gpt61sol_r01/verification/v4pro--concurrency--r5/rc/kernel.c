/*
 * kernel.c — deterministic cooperative kernel.
 *
 * There is no real concurrency: the caller drives the system with k_run(),
 * which executes scheduling steps. One step invokes one READY thread function
 * once. All bookkeeping lives in fixed tables and statics owned by this
 * module: no system allocator, no threads, no signals, no atomics.
 */

#include "kernel.h"

/* What a BLOCKED (or signalled) thread is waiting for. */
#define W_NONE    0 /* not waiting for anything                              */
#define W_LOCK    1 /* waiting to acquire lock wait_obj                      */
#define W_COND    2 /* waiting on condition wait_obj; will re-acquire        */
                    /*   cond_lock after being signalled                     */
#define W_CONDSIG 3 /* signalled out of k_cond_wait; queued on lock cond_lock */
#define W_JOIN    4 /* waiting for thread wait_obj to exit                   */
#define W_JOIN_DONE 5 /* target exited; completion survives tid reuse        */

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;            /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    int wait_kind;        /* one of the W_* values above               */
    int wait_obj;         /* lock / cond / tid, depending on wait_kind */
    int cond_lock;        /* lock a cond waiter must re-acquire        */
    int in_queue;         /* currently present in the ready queue      */
    int joiners[K_MAX_THREADS]; /* FIFO of threads waiting for this exit */
    int join_count;
} kthread_t;

typedef struct {
    int used;
    int owner;            /* tid of the owner, or K_TID_NONE */
    int q[K_MAX_THREADS]; /* FIFO queue of waiting tids      */
    int qn;
} klock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS]; /* FIFO queue of waiting tids */
    int qn;
} kcond_t;

static kthread_t threads[K_MAX_THREADS];
static klock_t locks[K_MAX_LOCKS];
static kcond_t conds[K_MAX_CONDS];
static int cur_tid = K_TID_NONE;
static int ready_q[K_MAX_THREADS];
static int ready_count;

/* --- FIFO queue helpers (pop front / push front) --- */

static void q_push(int *q, int *qn, int tid)
{
    q[(*qn)++] = tid;
}

static int q_pop(int *q, int *qn)
{
    int t = q[0];
    int i;
    for (i = 1; i < *qn; i++)
        q[i - 1] = q[i];
    (*qn)--;
    return t;
}

static void q_push_front(int *q, int *qn, int tid)
{
    int i;
    for (i = *qn; i > 0; i--)
        q[i] = q[i - 1];
    q[0] = tid;
    (*qn)++;
}

/* --- thread lifecycle helpers --- */

static void ready_remove(int tid)
{
    int i, j;
    if (!threads[tid].in_queue)
        return;
    for (i = 0; i < ready_count; i++) {
        if (ready_q[i] == tid) {
            for (j = i + 1; j < ready_count; j++)
                ready_q[j - 1] = ready_q[j];
            ready_count--;
            break;
        }
    }
    threads[tid].in_queue = 0;
}

static void ready_push(int tid)
{
    ready_remove(tid);
    q_push(ready_q, &ready_count, tid);
    threads[tid].in_queue = 1;
}

static void block(int tid)
{
    ready_remove(tid);
    threads[tid].state = K_BLOCKED;
}

static void wake(int tid)
{
    threads[tid].state = K_READY;
    ready_push(tid);
}

/* Remove the thread that has waited longest in the READY FIFO. */
static int pick_next(void)
{
    int tid;
    if (ready_count == 0)
        return K_TID_NONE;
    tid = q_pop(ready_q, &ready_count);
    threads[tid].in_queue = 0;
    return tid;
}

/* Transfer ownership before making the next lock waiter runnable. */
static void lock_handoff(int lock)
{
    locks[lock].owner = K_TID_NONE;
    if (locks[lock].qn > 0) {
        int w = q_pop(locks[lock].q, &locks[lock].qn);
        locks[lock].owner = w;
        wake(w);
    }
}

void k_init(void)
{
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].state = K_UNUSED;
        threads[i].wait_kind = W_NONE;
        threads[i].wait_obj = 0;
        threads[i].cond_lock = 0;
        threads[i].in_queue = 0;
        threads[i].join_count = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].used = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].qn = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        conds[i].used = 0;
        conds[i].qn = 0;
    }
    cur_tid = K_TID_NONE;
    ready_count = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;
    if (fn == NULL)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].state = K_READY;
            threads[i].wait_kind = W_NONE;
            threads[i].wait_obj = 0;
            threads[i].cond_lock = 0;
            threads[i].join_count = 0;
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
    int steps = 0;
    int tid;
    if (max_steps < 0)
        return -1;
    while (steps < max_steps) {
        tid = pick_next();
        if (tid < 0)
            break;
        cur_tid = tid;
        threads[tid].in_queue = 0;
        threads[tid].fn(threads[tid].arg);
        steps++;
        if (threads[tid].state == K_READY && !threads[tid].in_queue)
            ready_push(tid);
        cur_tid = K_TID_NONE;
    }
    return steps;
}

void k_yield(void)
{
    if (cur_tid == K_TID_NONE)
        return;
    if (threads[cur_tid].state != K_READY)
        return;
    ready_push(cur_tid);
}

void k_exit(void)
{
    int tid = cur_tid;
    if (tid == K_TID_NONE)
        return;
    ready_remove(tid);
    threads[tid].state = K_EXITED;
    while (threads[tid].join_count > 0) {
        int w = q_pop(threads[tid].joiners, &threads[tid].join_count);
        threads[w].wait_kind = W_JOIN_DONE;
        wake(w);
    }
}

int k_join(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS || threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (cur_tid == K_TID_NONE || tid == cur_tid)
        return -K_EINVAL;
    if ((threads[cur_tid].wait_kind == W_JOIN_DONE &&
         threads[cur_tid].wait_obj == tid) ||
        threads[tid].state == K_EXITED) {
        threads[cur_tid].wait_kind = W_NONE;
        return 0;
    }
    if (threads[cur_tid].wait_kind != W_JOIN ||
        threads[cur_tid].wait_obj != tid) {
        threads[cur_tid].wait_kind = W_JOIN;
        threads[cur_tid].wait_obj = tid;
        q_push(threads[tid].joiners, &threads[tid].join_count, cur_tid);
    }
    block(cur_tid);
    return K_PENDING;
}

int k_lock_create(void)
{
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].used) {
            locks[i].used = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used)
        return -K_EINVAL;
    if (cur_tid == K_TID_NONE)
        return -K_EINVAL;
    if (locks[lock].owner == cur_tid) {
        if (threads[cur_tid].wait_kind == W_LOCK &&
            threads[cur_tid].wait_obj == lock) {
            threads[cur_tid].wait_kind = W_NONE;
            return 0;
        }
        return -K_EPERM;
    }
    if (locks[lock].owner == K_TID_NONE) {
        locks[lock].owner = cur_tid;
        threads[cur_tid].wait_kind = W_NONE;
        return 0;
    }
    if (threads[cur_tid].wait_kind == W_LOCK &&
        threads[cur_tid].wait_obj == lock) {
        block(cur_tid);
        return K_PENDING;
    }
    threads[cur_tid].wait_kind = W_LOCK;
    threads[cur_tid].wait_obj = lock;
    q_push(locks[lock].q, &locks[lock].qn, cur_tid);
    block(cur_tid);
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used)
        return -K_EINVAL;
    if (cur_tid == K_TID_NONE)
        return -K_EINVAL;
    if (locks[lock].owner != cur_tid)
        return -K_EPERM;
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used)
        return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].qn > 0)
        return -K_EBUSY;
    locks[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used)
        return K_TID_NONE;
    return locks[lock].owner;
}

int k_cond_create(void)
{
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].used) {
            conds[i].used = 1;
            conds[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].used)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used)
        return -K_EINVAL;
    if (cur_tid == K_TID_NONE)
        return -K_EINVAL;

    if (threads[cur_tid].wait_kind == W_CONDSIG &&
        threads[cur_tid].wait_obj == cond &&
        threads[cur_tid].cond_lock == lock) {
        /* Only the ownership handoff may unblock a signalled waiter. */
        if (locks[lock].owner != cur_tid)
            return -K_EINVAL;
        threads[cur_tid].wait_kind = W_NONE;
        return 0;
    }

    if (locks[lock].owner != cur_tid)
        return -K_EINVAL;

    threads[cur_tid].wait_kind = W_COND;
    threads[cur_tid].wait_obj = cond;
    threads[cur_tid].cond_lock = lock;
    q_push(conds[cond].q, &conds[cond].qn, cur_tid);
    block(cur_tid);
    lock_handoff(lock);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int w, lock;
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].used)
        return -K_EINVAL;
    if (conds[cond].qn == 0)
        return 0;
    w = q_pop(conds[cond].q, &conds[cond].qn);
    lock = threads[w].cond_lock;
    q_push_front(locks[lock].q, &locks[lock].qn, w);
    threads[w].wait_kind = W_CONDSIG;
    if (locks[lock].owner == K_TID_NONE)
        lock_handoff(lock);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int n, i, w, lock;
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].used)
        return -K_EINVAL;
    n = conds[cond].qn;
    /* move every waiter to the front of its lock's queue, preserving
     * FIFO order for waiters that share one lock */
    for (i = n - 1; i >= 0; i--) {
        w = conds[cond].q[i];
        lock = threads[w].cond_lock;
        q_push_front(locks[lock].q, &locks[lock].qn, w);
        threads[w].wait_kind = W_CONDSIG;
    }
    /* Queue the entire batch before granting a free lock to its FIFO head. */
    for (i = 0; i < n; i++) {
        w = conds[cond].q[i];
        lock = threads[w].cond_lock;
        if (locks[lock].owner == K_TID_NONE)
            lock_handoff(lock);
    }
    conds[cond].qn = 0;
    return 0;
}

int k_cond_destroy(int cond)
{
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].used)
        return -K_EINVAL;
    if (conds[cond].qn > 0)
        return -K_EBUSY;
    conds[cond].used = 0;
    return 0;
}
