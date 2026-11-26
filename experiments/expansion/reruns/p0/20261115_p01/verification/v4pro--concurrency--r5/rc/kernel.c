/*
 * kernel.c — deterministic cooperative kernel.
 *
 * There is no real concurrency: the caller drives the system with k_run(),
 * which executes scheduling steps. One step invokes one READY thread function
 * once. All bookkeeping lives in fixed tables and statics owned by this
 * module: no system allocator, no threads, no signals, no atomics.
 */

#include "kernel.h"

/* What a BLOCKED (or woken) thread is waiting for. */
#define W_NONE    0 /* not waiting for anything                              */
#define W_LOCK    1 /* waiting to acquire lock wait_obj                      */
#define W_COND    2 /* waiting on cond wait_obj; will re-acquire cond_lock   */
#define W_CONDSIG 3 /* signalled out of k_cond_wait; queued on lock cond_lock
                     * until it is handed that lock                          */
#define W_JOIN    4 /* waiting for thread wait_obj to exit                   */

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;            /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    int wait_kind;        /* one of the W_* values above               */
    int wait_obj;         /* lock / cond / tid, depending on wait_kind */
    int cond_lock;        /* lock a cond waiter must re-acquire        */
    int in_ready;         /* currently present in the READY queue      */
    unsigned long age;    /* READY enqueue sequence (FIFO order)       */
    int joinq[K_MAX_THREADS]; /* FIFO of threads blocked joining us     */
    int joinqn;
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
static unsigned long g_seq; /* monotonically increasing READY enqueue stamp */

/* --- FIFO queue helpers ------------------------------------------------- */

static int q_contains(const int *q, int qn, int tid)
{
    int i;
    for (i = 0; i < qn; i++)
        if (q[i] == tid)
            return 1;
    return 0;
}

static void q_push(int *q, int *qn, int tid)
{
    if (*qn >= K_MAX_THREADS || q_contains(q, *qn, tid))
        return;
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

static void q_insert(int *q, int *qn, int pos, int tid)
{
    int i;
    if (*qn < 0 || *qn >= K_MAX_THREADS || q_contains(q, *qn, tid))
        return;
    if (pos < 0)
        pos = 0;
    if (pos > *qn)
        pos = *qn;
    for (i = *qn; i > pos; i--)
        q[i] = q[i - 1];
    q[pos] = tid;
    (*qn)++;
}

/* --- thread lifecycle helpers ------------------------------------------ */

/* Put tid at the back of the READY queue (never twice).  The global
 * sequence stamp makes wake order the READY order even when several
 * threads are woken within one step. */
static void ready_push(int tid)
{
    threads[tid].state = K_READY;
    if (!threads[tid].in_ready) {
        threads[tid].in_ready = 1;
        threads[tid].age = ++g_seq;
    }
}

static void block(int tid)
{
    threads[tid].state = K_BLOCKED;
    threads[tid].in_ready = 0;
}

/* The READY thread that has been READY the longest; ties by lower tid. */
static int pick_next(void)
{
    int best = -1;
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state != K_READY || !threads[i].in_ready)
            continue;
        if (best < 0 || threads[i].age < threads[best].age ||
            (threads[i].age == threads[best].age && i < best))
            best = i;
    }
    return best;
}

/* --- lock helpers ------------------------------------------------------- */

/* Hand an idle lock to the waiter at the head of its queue. */
static void lock_handoff(klock_t *lk)
{
    int w;
    if (lk->owner != K_TID_NONE || lk->qn == 0)
        return;
    w = q_pop(lk->q, &lk->qn);
    lk->owner = w;
    if (threads[w].state == K_BLOCKED)
        ready_push(w);
}

/* Position of a freshly signalled cond waiter in a lock queue: signalled
 * waiters keep their condition-FIFO order and go ahead of plain acquirers. */
static int lock_sig_pos(const klock_t *lk)
{
    int i = 0;
    while (i < lk->qn && threads[lk->q[i]].wait_kind == W_CONDSIG)
        i++;
    return i;
}

static void lock_add_signalled(int lock, int tid)
{
    klock_t *lk;
    if (lock < 0 || lock >= K_MAX_LOCKS)
        return;
    lk = &locks[lock];
    threads[tid].wait_kind = W_CONDSIG;
    if (q_contains(lk->q, lk->qn, tid))
        return;
    q_insert(lk->q, &lk->qn, lock_sig_pos(lk), tid);
}

/* True when some condition waiter still relies on this lock. */
static int lock_needed_by_cond_waiter(int lock)
{
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if ((threads[i].wait_kind == W_COND ||
             threads[i].wait_kind == W_CONDSIG) &&
            threads[i].cond_lock == lock)
            return 1;
    }
    return 0;
}

/* --- public API --------------------------------------------------------- */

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
        threads[i].in_ready = 0;
        threads[i].age = 0;
        threads[i].joinqn = 0;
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
    g_seq = 0;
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
            threads[i].in_ready = 0;
            threads[i].age = 0;
            threads[i].joinqn = 0;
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
        threads[tid].in_ready = 0;
        threads[tid].fn(threads[tid].arg);
        steps++;
        if (threads[tid].state == K_READY && !threads[tid].in_ready)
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
    int me, j;
    if (cur_tid == K_TID_NONE)
        return;
    me = cur_tid;
    if (threads[me].state == K_EXITED)
        return;
    threads[me].state = K_EXITED;
    threads[me].in_ready = 0;
    /* Wake everyone blocked in k_join(me), oldest join first. */
    while (threads[me].joinqn > 0) {
        j = q_pop(threads[me].joinq, &threads[me].joinqn);
        if (threads[j].state == K_BLOCKED &&
            threads[j].wait_kind == W_JOIN &&
            threads[j].wait_obj == me)
            ready_push(j);
    }
}

int k_join(int tid)
{
    kthread_t *me;

    if (tid < 0 || tid >= K_MAX_THREADS || threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (cur_tid == K_TID_NONE || tid == cur_tid)
        return -K_EINVAL;

    me = &threads[cur_tid];

    if (threads[tid].state == K_EXITED) {
        if (me->wait_kind == W_JOIN && me->wait_obj == tid)
            me->wait_kind = W_NONE;
        return 0;
    }
    if (me->wait_kind == W_JOIN && me->wait_obj == tid) {
        /* We were woken because the target exited (a later spawn may have
         * reused the slot meanwhile): the join is already satisfied. */
        me->wait_kind = W_NONE;
        return 0;
    }

    me->wait_kind = W_JOIN;
    me->wait_obj = tid;
    me->cond_lock = 0;
    q_push(threads[tid].joinq, &threads[tid].joinqn, cur_tid);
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
    klock_t *lk;
    kthread_t *me;

    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used)
        return -K_EINVAL;
    if (cur_tid == K_TID_NONE)
        return -K_EINVAL;

    lk = &locks[lock];
    me = &threads[cur_tid];

    if (lk->owner == cur_tid) {
        /* The caller already holds it: this is either the retry of a
         * completed handoff or a thread restarting its step after being
         * handed the lock by a signal.  Acquire only ever fails with
         * -K_EINVAL (see kernel.h), so both complete with 0. */
        if (me->wait_kind == W_LOCK && me->wait_obj == lock)
            me->wait_kind = W_NONE;
        return 0;
    }
    if (lk->owner == K_TID_NONE && lk->qn == 0) {
        lk->owner = cur_tid;
        me->wait_kind = W_NONE;
        return 0;
    }
    /* A free lock never skips its queue (no barging). */
    if (lk->owner == K_TID_NONE) {
        lock_handoff(lk);
        if (lk->owner == K_TID_NONE) {
            lk->owner = cur_tid;
            me->wait_kind = W_NONE;
            return 0;
        }
    }
    if (me->wait_kind == W_LOCK && me->wait_obj == lock) {
        /* already queued: stay in place */
        block(cur_tid);
        return K_PENDING;
    }
    me->wait_kind = W_LOCK;
    me->wait_obj = lock;
    me->cond_lock = 0;
    q_push(lk->q, &lk->qn, cur_tid);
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
    locks[lock].owner = K_TID_NONE;
    lock_handoff(&locks[lock]);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used)
        return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].qn > 0)
        return -K_EBUSY;
    if (lock_needed_by_cond_waiter(lock))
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
    kthread_t *me;
    kcond_t *c;

    if (cur_tid == K_TID_NONE)
        return -K_EINVAL;
    me = &threads[cur_tid];

    /* Retry of a wait that a signal already woke us from: this is not a new
     * wait (the condition may even have been destroyed meanwhile), it just
     * completes once we own the lock again. */
    if (me->wait_kind == W_CONDSIG &&
        me->wait_obj == cond && me->cond_lock == lock) {
        if (lock >= 0 && lock < K_MAX_LOCKS && locks[lock].used &&
            locks[lock].owner == cur_tid) {
            me->wait_kind = W_NONE;
            me->wait_obj = 0;
            me->cond_lock = 0;
            return 0;
        }
        block(cur_tid);
        return K_PENDING;
    }

    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].used)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used)
        return -K_EINVAL;
    if (locks[lock].owner != cur_tid)
        return -K_EINVAL;

    /* First wait: join the condition's FIFO queue, then release the lock
     * (handing it to the lock's longest-waiting waiter, if any). */
    c = &conds[cond];
    me->wait_kind = W_COND;
    me->wait_obj = cond;
    me->cond_lock = lock;
    q_push(c->q, &c->qn, cur_tid);

    locks[lock].owner = K_TID_NONE;
    lock_handoff(&locks[lock]);

    block(cur_tid);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    kcond_t *c;
    int w, lock;

    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].used)
        return -K_EINVAL;
    c = &conds[cond];
    if (c->qn == 0)
        return 0; /* no waiter: nothing is remembered */

    w = q_pop(c->q, &c->qn);
    lock = threads[w].cond_lock;
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used)
        return 0;
    /* The waiter stays K_BLOCKED until the lock is handed to it. */
    lock_add_signalled(lock, w);
    if (locks[lock].owner == K_TID_NONE)
        lock_handoff(&locks[lock]);
    return 0;
}

int k_cond_broadcast(int cond)
{
    kcond_t *c;
    int n, i, w, lock;

    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].used)
        return -K_EINVAL;
    c = &conds[cond];
    n = c->qn;
    if (n == 0)
        return 0;

    /* Move every waiter to its lock's signalled group in condition-FIFO
     * order, so an earlier waiter always gets the lock first. */
    for (i = 0; i < n; i++) {
        w = c->q[i];
        lock = threads[w].cond_lock;
        if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used)
            continue;
        lock_add_signalled(lock, w);
    }
    c->qn = 0;

    /* An idle lock goes to the first waiter handed to it; the rest stay
     * K_BLOCKED and queue up behind it. */
    for (i = 0; i < n; i++) {
        w = c->q[i];
        lock = threads[w].cond_lock;
        if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used)
            continue;
        if (locks[lock].owner == K_TID_NONE &&
            locks[lock].qn > 0 && locks[lock].q[0] == w)
            lock_handoff(&locks[lock]);
    }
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
