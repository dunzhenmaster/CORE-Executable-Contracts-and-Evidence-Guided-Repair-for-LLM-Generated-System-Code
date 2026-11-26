#include "kernel.h"
#include <setjmp.h>

/*
 * Deterministic cooperative kernel. All state lives in fixed-size static
 * tables; there is no allocator, no real threading and no I/O.
 *
 * Scheduling: a single FIFO ready ring (rq). A thread is popped from the
 * front for one step; if its function returns while still READY it is pushed
 * straight back to the back. FIFO order, together with lowest-slot-first
 * spawn allocation, gives the required age/tid ordering.
 *
 * Blocking: a blocked TCB records what it waits on in wait_lock / wait_cond /
 * join_tid and sits in the corresponding object's waiter array. Blocking
 * primitives return K_PENDING; when the TCB is made READY again the thread
 * function re-invokes the primitive, which then completes (returns 0) or
 * returns K_PENDING again without double-queueing.
 */

struct tcb {
    k_thread_fn fn;
    void *arg;
    int state;                 /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    int wait_lock;             /* lock handle queued on, or K_HANDLE_NONE   */
    int wait_cond;             /* cond handle queued on, or K_HANDLE_NONE   */
    int join_tid;              /* thread being joined, or K_TID_NONE        */
    int in_ready;              /* membership guard for the ready ring       */
};

struct lock_obj {
    int in_use;
    int owner;                 /* tid, or K_TID_NONE */
    int q[K_MAX_THREADS];      /* FIFO of waiting tids */
    int qn;
};

struct cond_obj {
    int in_use;
    int q[K_MAX_THREADS];      /* FIFO of waiting tids */
    int qn;
};

static struct tcb      T[K_MAX_THREADS];
static struct lock_obj L[K_MAX_LOCKS];
static struct cond_obj C[K_MAX_CONDS];

static int      k_current_tid;
static jmp_buf  k_exit_jmp;

/* Ready ring. */
static int rq[K_MAX_THREADS];
static int rq_head;
static int rq_count;

/* ---------- small helpers ---------- */

static int valid_lock(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && L[h].in_use;
}

static int valid_cond(int h)
{
    return h >= 0 && h < K_MAX_CONDS && C[h].in_use;
}

static void rq_push(int tid)
{
    if (T[tid].in_ready)
        return;
    rq[(rq_head + rq_count) % K_MAX_THREADS] = tid;
    rq_count++;
    T[tid].in_ready = 1;
}

static int rq_pop(void)
{
    int tid;

    if (rq_count == 0)
        return K_TID_NONE;
    tid = rq[rq_head];
    rq_head = (rq_head + 1) % K_MAX_THREADS;
    rq_count--;
    T[tid].in_ready = 0;
    return tid;
}

static void make_ready(int tid)
{
    T[tid].state = K_READY;
    if (!T[tid].in_ready)
        rq_push(tid);
}

static void lock_q_push_back(int l, int tid)
{
    L[l].q[L[l].qn++] = tid;
}

static int lock_q_pop_front(int l)
{
    int tid = L[l].q[0];
    int i;

    for (i = 1; i < L[l].qn; i++)
        L[l].q[i - 1] = L[l].q[i];
    L[l].qn--;
    return tid;
}

static void lock_q_push_front(int l, int tid)
{
    int i;

    for (i = L[l].qn; i > 0; i--)
        L[l].q[i] = L[l].q[i - 1];
    L[l].q[0] = tid;
    L[l].qn++;
}

/* Insert at an arbitrary position (0 == front), shifting later entries. */
static void lock_q_insert_at(int l, int pos, int tid)
{
    int i;

    for (i = L[l].qn; i > pos; i--)
        L[l].q[i] = L[l].q[i - 1];
    L[l].q[pos] = tid;
    L[l].qn++;
}

static int cond_q_pop_front(int c)
{
    int tid = C[c].q[0];
    int i;

    for (i = 1; i < C[c].qn; i++)
        C[c].q[i - 1] = C[c].q[i];
    C[c].qn--;
    return tid;
}

/* Hand a held lock to its longest-waiting waiter, or free it. */
static void release_lock(int l)
{
    if (L[l].qn > 0) {
        int w = lock_q_pop_front(l);

        L[l].owner = w;
        T[w].wait_lock = K_HANDLE_NONE;
        /* A cond-signalled waiter may already be READY/in the ready ring. */
        make_ready(w);
    } else {
        L[l].owner = K_TID_NONE;
    }
}

/* ---------- lifecycle ---------- */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        T[i].fn = 0;
        T[i].arg = 0;
        T[i].state = K_UNUSED;
        T[i].wait_lock = K_HANDLE_NONE;
        T[i].wait_cond = K_HANDLE_NONE;
        T[i].join_tid = K_TID_NONE;
        T[i].in_ready = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        L[i].in_use = 0;
        L[i].owner = K_TID_NONE;
        L[i].qn = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        C[i].in_use = 0;
        C[i].qn = 0;
    }
    rq_head = 0;
    rq_count = 0;
    k_current_tid = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int tid;
    int i;

    if (fn == 0)
        return K_TID_NONE;
    tid = K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (T[i].state == K_UNUSED || T[i].state == K_EXITED) {
            tid = i;
            break;
        }
    }
    if (tid == K_TID_NONE)
        return K_TID_NONE;

    T[tid].fn = fn;
    T[tid].arg = arg;
    T[tid].state = K_READY;
    T[tid].wait_lock = K_HANDLE_NONE;
    T[tid].wait_cond = K_HANDLE_NONE;
    T[tid].join_tid = K_TID_NONE;
    T[tid].in_ready = 0;
    rq_push(tid);
    return tid;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return T[tid].state;
}

int k_current(void)
{
    return k_current_tid;
}

int k_run(int max_steps)
{
    /* volatile: k_exit() longjmps back across these locals. */
    volatile int steps = 0;
    volatile int tid;

    if (max_steps < 0)
        return -1;

    while (steps < max_steps) {
        tid = rq_pop();
        if (tid == K_TID_NONE)
            break;

        k_current_tid = tid;
        if (setjmp(k_exit_jmp) == 0) {
            T[tid].fn(T[tid].arg);
            /* Normal return from the step function. */
            k_current_tid = K_TID_NONE;
            if (T[tid].state == K_READY)
                rq_push(tid);   /* back of the READY queue */
            /* BLOCKED: stays off the ready ring until woken.
             * EXITED only happens via k_exit's longjmp. */
        } else {
            /* Control returned here from k_exit(); cleanup already done. */
            k_current_tid = K_TID_NONE;
        }
        steps++;
    }
    return steps;
}

void k_yield(void)
{
    /* A function return already places the caller at the back of the ring. */
}

void k_exit(void)
{
    int tid = k_current_tid;
    int i;

    if (tid == K_TID_NONE)
        return;

    T[tid].state = K_EXITED;

    /* Detach the caller from any lock or condition queue it sits on, so a
     * later release/signal cannot resurrect an exited thread. */
    for (i = 0; i < K_MAX_LOCKS; i++) {
        int j, w = 0;

        if (!L[i].in_use)
            continue;
        for (j = 0; j < L[i].qn; j++) {
            if (L[i].q[j] != tid)
                L[i].q[w++] = L[i].q[j];
        }
        L[i].qn = w;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        int j, w = 0;

        if (!C[i].in_use)
            continue;
        for (j = 0; j < C[i].qn; j++) {
            if (C[i].q[j] != tid)
                C[i].q[w++] = C[i].q[j];
        }
        C[i].qn = w;
    }
    T[tid].wait_lock = K_HANDLE_NONE;
    T[tid].wait_cond = K_HANDLE_NONE;

    /* Release any locks still held, handing them to queued waiters. */
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (L[i].in_use && L[i].owner == tid)
            release_lock(i);
    }

    /* Wake every thread blocked joining this one. */
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (T[i].state == K_BLOCKED && T[i].join_tid == tid) {
            T[i].join_tid = K_TID_NONE;
            make_ready(i);
        }
    }

    longjmp(k_exit_jmp, 1);
}

int k_join(int target)
{
    int tid = k_current_tid;

    if (tid == K_TID_NONE)
        return -K_EINVAL;
    if (target < 0 || target >= K_MAX_THREADS ||
        T[target].state == K_UNUSED)
        return -K_EINVAL;
    if (target == tid)
        return -K_EINVAL;

    if (T[target].state == K_EXITED) {
        T[tid].join_tid = K_TID_NONE;
        return 0;
    }
    if (T[tid].join_tid == target)
        return K_PENDING;

    T[tid].join_tid = target;
    T[tid].state = K_BLOCKED;
    return K_PENDING;
}

/* ---------- locks ---------- */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!L[i].in_use) {
            L[i].in_use = 1;
            L[i].owner = K_TID_NONE;
            L[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int tid = k_current_tid;

    if (!valid_lock(lock) || tid == K_TID_NONE)
        return -K_EINVAL;

    if (L[lock].owner == tid) {
        T[tid].wait_lock = K_HANDLE_NONE;
        return 0;
    }

    /* Retried while still queued (e.g. a signalled cond waiter). */
    if (T[tid].wait_lock == lock)
        return K_PENDING;

    if (L[lock].owner == K_TID_NONE) {
        L[lock].owner = tid;
        return 0;
    }

    lock_q_push_back(lock, tid);
    T[tid].wait_lock = lock;
    T[tid].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int tid = k_current_tid;

    if (!valid_lock(lock) || tid == K_TID_NONE)
        return -K_EINVAL;
    if (L[lock].owner != tid)
        return -K_EPERM;

    release_lock(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!valid_lock(lock))
        return -K_EINVAL;
    if (L[lock].owner != K_TID_NONE || L[lock].qn > 0)
        return -K_EBUSY;

    L[lock].in_use = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!valid_lock(lock))
        return K_TID_NONE;
    return L[lock].owner;
}

/* ---------- condition variables ---------- */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!C[i].in_use) {
            C[i].in_use = 1;
            C[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int tid = k_current_tid;

    if (!valid_cond(cond) || !valid_lock(lock) || tid == K_TID_NONE)
        return -K_EINVAL;
    if (L[lock].owner != tid)
        return -K_EINVAL;

    /* Still parked on the condition queue. */
    if (T[tid].wait_cond == cond)
        return K_PENDING;

    /* Signalled: parked on the lock queue, waiting to own it again. */
    if (T[tid].wait_lock == lock) {
        if (L[lock].owner == tid) {
            T[tid].wait_lock = K_HANDLE_NONE;
            return 0;
        }
        return K_PENDING;
    }

    /* First invocation: release the lock, queue on the cond, block. */
    C[cond].q[C[cond].qn++] = tid;
    T[tid].wait_cond = cond;
    T[tid].wait_lock = lock;
    T[tid].state = K_BLOCKED;
    release_lock(lock);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int w;
    int l;

    if (!valid_cond(cond) || C[cond].qn == 0)
        return 0;

    w = cond_q_pop_front(cond);
    l = T[w].wait_lock;
    T[w].wait_cond = K_HANDLE_NONE;
    if (valid_lock(l)) {
        if (L[l].owner == K_TID_NONE) {
            /* Unowned: hand it straight over; the wait completes on retry.
             * wait_lock is left set so k_cond_wait's retry path recognises
             * this waiter rather than re-queueing it. */
            L[l].owner = w;
        } else {
            lock_q_push_front(l, w);
        }
    }
    make_ready(w);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int n;
    int i;
    int w;
    int l;
    int ahead[K_MAX_LOCKS];

    if (!valid_cond(cond))
        return 0;

    for (i = 0; i < K_MAX_LOCKS; i++)
        ahead[i] = 0;

    n = C[cond].qn;
    /* Oldest first: the oldest waiter of each lock gets an unowned lock,
     * and queued signalled waiters stay FIFO, ahead of pre-existing
     * lock-queue entries (they are inserted at the front in order). */
    for (i = 0; i < n; i++) {
        w = C[cond].q[i];
        l = T[w].wait_lock;
        T[w].wait_cond = K_HANDLE_NONE;
        if (valid_lock(l)) {
            if (L[l].owner == K_TID_NONE) {
                L[l].owner = w;   /* granted directly; wait_lock kept */
            } else {
                lock_q_insert_at(l, ahead[l], w);
                ahead[l]++;
            }
        }
        make_ready(w);
    }
    C[cond].qn = 0;
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!valid_cond(cond))
        return -K_EINVAL;
    if (C[cond].qn > 0)
        return -K_EBUSY;

    C[cond].in_use = 0;
    return 0;
}
