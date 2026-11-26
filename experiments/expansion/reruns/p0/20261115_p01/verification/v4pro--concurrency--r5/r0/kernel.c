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

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;            /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    int wait_kind;        /* one of the W_* values above               */
    int wait_obj;         /* lock / cond / tid, depending on wait_kind */
    int cond_lock;        /* lock a cond waiter must re-acquire        */
    int in_queue;         /* currently present in the ready queue      */
    unsigned long age;    /* step counter when it last became READY    */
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
static unsigned long g_step; /* steps executed so far */
static unsigned long ready_seq; /* readiness order: strictly increasing per push */

/* --- FIFO queue helpers (pop front / push back) --- */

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

/* Is tid present in this lock's queue? */
static int lq_contains(int lock, int tid)
{
    int i;
    for (i = 0; i < locks[lock].qn; i++)
        if (locks[lock].q[i] == tid)
            return 1;
    return 0;
}

/* Remove tid from a queue if present (keeps the remaining order). */
static void q_remove(int *q, int *qn, int tid)
{
    int i, j;
    for (i = 0; i < *qn; i++) {
        if (q[i] == tid) {
            for (j = i + 1; j < *qn; j++)
                q[j - 1] = q[j];
            (*qn)--;
            return;
        }
    }
}

/*
 * Give a just-signalled condition waiter its place in the lock's queue.
 * Waiters that were already signalled are served first, in the order they
 * were signalled, so the new waiter goes behind that front group and ahead
 * of every thread that merely queued up for k_lock_acquire().
 */
static void lq_add_signalled(int lock, int tid)
{
    int i, pos;
    if (locks[lock].qn >= K_MAX_THREADS)
        return;                    /* cannot happen: at most 7 peers */
    pos = 0;
    while (pos < locks[lock].qn &&
           threads[locks[lock].q[pos]].wait_kind == W_CONDSIG)
        pos++;
    for (i = locks[lock].qn; i > pos; i--)
        locks[lock].q[i] = locks[lock].q[i - 1];
    locks[lock].q[pos] = tid;
    locks[lock].qn++;
}

/* --- thread lifecycle helpers --- */

static void ready_push(int tid)
{
    threads[tid].age = ++ready_seq;
    threads[tid].in_queue = 1;
}

static void block(int tid)
{
    threads[tid].state = K_BLOCKED;
    threads[tid].in_queue = 0;
}

static void wake(int tid)
{
    threads[tid].state = K_READY;
    ready_push(tid);
}

/* The READY thread that has been READY the longest; ties by lower tid. */
static int pick_next(void)
{
    int best = -1;
    unsigned long best_age = 0;
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_READY && threads[i].in_queue) {
            if (best < 0 || threads[i].age < best_age ||
                (threads[i].age == best_age && i < best)) {
                best = i;
                best_age = threads[i].age;
            }
        }
    }
    return best;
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
        threads[i].age = 0;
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
    g_step = 0;
    ready_seq = 0;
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
        g_step++;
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
    int i;
    if (cur_tid == K_TID_NONE)
        return;
    threads[cur_tid].state = K_EXITED;
    threads[cur_tid].in_queue = 0;
    threads[cur_tid].wait_kind = W_NONE;
    /* an exiting thread must not be left behind in any wait queue */
    for (i = 0; i < K_MAX_LOCKS; i++)
        q_remove(locks[i].q, &locks[i].qn, cur_tid);
    for (i = 0; i < K_MAX_CONDS; i++)
        q_remove(conds[i].q, &conds[i].qn, cur_tid);
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].wait_kind == W_JOIN &&
            threads[i].wait_obj == cur_tid &&
            threads[i].state == K_BLOCKED)
            wake(i);
    }
}

int k_join(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS || threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (cur_tid == K_TID_NONE || tid == cur_tid)
        return -K_EINVAL;
    /* A running thread is not blocked in a join, so a W_JOIN state left on it
     * means the join it was waiting for has completed.  Drop that state; the
     * join completes if it was for this target (or this target has exited). */
    if (threads[cur_tid].wait_kind == W_JOIN) {
        int done = (threads[cur_tid].wait_obj == tid) ||
                   (threads[tid].state == K_EXITED);
        threads[cur_tid].wait_kind = W_NONE;
        threads[cur_tid].wait_obj = 0;
        if (done)
            return 0;
    } else if (threads[tid].state == K_EXITED) {
        return 0;
    }
    threads[cur_tid].wait_kind = W_JOIN;
    threads[cur_tid].wait_obj = tid;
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
        /* The lock is already ours, so the acquisition has succeeded.  This is
         * the documented retry path when a blocked waiter was handed the lock
         * (W_LOCK); it also covers a thread that still holds the lock across a
         * blocking call and re-executes its acquire after being woken.  The
         * condition-wait state must survive so that the pending k_cond_wait()
         * still completes. */
        if (threads[cur_tid].wait_kind == W_LOCK &&
            threads[cur_tid].wait_obj == lock) {
            q_remove(locks[lock].q, &locks[lock].qn, cur_tid);
            threads[cur_tid].wait_kind = W_NONE;
        }
        return 0;
    }
    if (locks[lock].owner == K_TID_NONE) {
        q_remove(locks[lock].q, &locks[lock].qn, cur_tid);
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
    if (cur_tid == K_TID_NONE || locks[lock].owner != cur_tid)
        return -K_EPERM;
    locks[lock].owner = K_TID_NONE;
    if (locks[lock].qn > 0) {
        int w = q_pop(locks[lock].q, &locks[lock].qn);
        locks[lock].owner = w;
        if (threads[w].state == K_BLOCKED)
            wake(w);
    }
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

    if (threads[cur_tid].wait_kind == W_CONDSIG) {
        /* retry after being signalled: complete once we hold the lock */
        if (locks[lock].owner == cur_tid) {
            q_remove(locks[lock].q, &locks[lock].qn, cur_tid);
            threads[cur_tid].wait_kind = W_NONE;
            return 0;
        }
        if (locks[lock].owner == K_TID_NONE) {
            q_remove(locks[lock].q, &locks[lock].qn, cur_tid);
            locks[lock].owner = cur_tid;
            threads[cur_tid].wait_kind = W_NONE;
            return 0;
        }
        /* the lock is still held: keep waiting at the front of its queue */
        if (!lq_contains(lock, cur_tid))
            lq_add_signalled(lock, cur_tid);
        block(cur_tid);
        return K_PENDING;
    }

    if (locks[lock].owner != cur_tid)
        return -K_EINVAL;

    /* release the lock, handing it to the longest-waiting waiter if any */
    q_remove(locks[lock].q, &locks[lock].qn, cur_tid);
    locks[lock].owner = K_TID_NONE;
    if (locks[lock].qn > 0) {
        int w = q_pop(locks[lock].q, &locks[lock].qn);
        locks[lock].owner = w;
        if (threads[w].state == K_BLOCKED)
            wake(w);
    }

    if (threads[cur_tid].wait_kind == W_COND &&
        threads[cur_tid].wait_obj == cond) {
        block(cur_tid);
        return K_PENDING;
    }
    threads[cur_tid].wait_kind = W_COND;
    threads[cur_tid].wait_obj = cond;
    threads[cur_tid].cond_lock = lock;
    q_push(conds[cond].q, &conds[cond].qn, cur_tid);
    block(cur_tid);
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
    threads[w].wait_kind = W_CONDSIG;
    if (lq_contains(lock, w))
        q_remove(locks[lock].q, &locks[lock].qn, w);
    lq_add_signalled(lock, w);
    if (threads[w].state == K_BLOCKED)
        wake(w);
    if (locks[lock].owner == K_TID_NONE && locks[lock].qn > 0 &&
        locks[lock].q[0] == w) {
        /* the lock is free: hand it over right away */
        locks[lock].owner = w;
        (void)q_pop(locks[lock].q, &locks[lock].qn);
    }
    return 0;
}

int k_cond_broadcast(int cond)
{
    int n, i, w, lock;
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].used)
        return -K_EINVAL;
    n = conds[cond].qn;
    /* move every waiter into the front group of its lock's queue, keeping
     * the condition's FIFO order (waiters signalled earlier stay ahead) */
    for (i = 0; i < n; i++) {
        w = conds[cond].q[i];
        lock = threads[w].cond_lock;
        threads[w].wait_kind = W_CONDSIG;
        if (lq_contains(lock, w))
            q_remove(locks[lock].q, &locks[lock].qn, w);
        lq_add_signalled(lock, w);
        if (threads[w].state == K_BLOCKED)
            wake(w);
    }
    /* a free lock is handed to its front waiter immediately */
    for (i = 0; i < n; i++) {
        w = conds[cond].q[i];
        lock = threads[w].cond_lock;
        if (locks[lock].owner == K_TID_NONE &&
            locks[lock].qn > 0 && locks[lock].q[0] == w) {
            locks[lock].owner = w;
            (void)q_pop(locks[lock].q, &locks[lock].qn);
        }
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
