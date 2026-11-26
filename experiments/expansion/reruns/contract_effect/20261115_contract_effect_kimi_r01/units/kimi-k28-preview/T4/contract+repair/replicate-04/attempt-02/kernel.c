/*
 * Deterministic cooperative kernel — implementation of contract.md.
 *
 * Bookkeeping lives entirely in fixed tables / statics. No system allocator,
 * no threads, no signals, no atomics, no filesystem access.
 */
#include "kernel.h"

#include <string.h>

/* ---------------- thread table ---------------- */
static struct {
    int state;                              /* K_UNUSED/K_READY/K_BLOCKED/K_EXITED */
    k_thread_fn fn;
    void *arg;
    int joiners[K_MAX_THREADS];             /* tids blocked in k_join(this), FIFO */
    int jn;
    int wait_lock;                          /* lock paired with an in-progress cond wait, or -1 */
    int wcond;                              /* cond this thread was signalled off, awaiting the lock, or -1 */
    int cond_retry;                         /* cond whose k_cond_wait retry must complete with 0, or -1 */
} th[K_MAX_THREADS];

/* ---------------- lock table ---------------- */
static struct {
    int used;
    int owner;                              /* tid or K_TID_NONE */
    int q[K_MAX_THREADS];                   /* FIFO wait queue, front at index 0 */
    int qn;
} lk[K_MAX_LOCKS];

/* ---------------- condition variable table ---------------- */
static struct {
    int used;
    int q[K_MAX_THREADS];                   /* FIFO wait queue, front at index 0 */
    int qn;
} cd[K_MAX_CONDS];

/* ---------------- READY queue (circular, FIFO) ---------------- */
static int rq[K_MAX_THREADS];
static int rq_head;
static int rq_count;

static int cur = K_TID_NONE;                /* tid being invoked, or K_TID_NONE outside a step */
static int in_step;                         /* nonzero while a thread function is invoked */

/* ---------------- small helpers ---------------- */
static int rq_push(int tid)
{
    if (rq_count >= K_MAX_THREADS) return -1;
    rq[(rq_head + rq_count) % K_MAX_THREADS] = tid;
    rq_count++;
    return 0;
}

static int rq_pop(int *tid)
{
    if (rq_count == 0) return -1;
    *tid = rq[rq_head];
    rq_head = (rq_head + 1) % K_MAX_THREADS;
    rq_count--;
    return 0;
}

static int q_find(const int *q, int n, int tid)
{
    for (int i = 0; i < n; i++)
        if (q[i] == tid) return i;
    return -1;
}

static void q_push_back(int *q, int *n, int tid)
{
    q[(*n)++] = tid;
}

static void q_push_front(int *q, int *n, int tid)
{
    memmove(q + 1, q, sizeof(int) * (size_t)(*n));
    q[0] = tid;
    (*n)++;
}

static int q_pop_front(int *q, int *n)
{
    int t = q[0];
    memmove(q, q + 1, sizeof(int) * (size_t)(*n - 1));
    (*n)--;
    return t;
}

/* Make a thread READY and enqueue it at the back of the READY queue. */
static void make_ready(int tid)
{
    if (th[tid].state != K_READY) {
        th[tid].state = K_READY;
        rq_push(tid);
    }
}

/*
 * Grant the lock at the front of its wait queue (used when ownership is
 * transferred: on release, or when a signalled cond waiter finds the lock
 * free). A waiter that was moved out of a cond queue carries wcond; once it
 * actually holds the lock its cond_wait retry must return 0.
 */
static void lock_grant_front(int lock)
{
    if (lk[lock].owner != K_TID_NONE || lk[lock].qn == 0) return;
    int t = q_pop_front(lk[lock].q, &lk[lock].qn);
    lk[lock].owner = t;
    make_ready(t);
    if (th[t].wcond != -1) {
        th[t].cond_retry = th[t].wcond;
        th[t].wcond = -1;
    }
}

/* Owner-initiated release: hand ownership to the longest waiter, else free. */
static void lock_release_internal(int lock)
{
    if (lk[lock].qn > 0) lock_grant_front(lock);
    else lk[lock].owner = K_TID_NONE;
}

/* ---------------- lifecycle ---------------- */
void k_init(void)
{
    for (int i = 0; i < K_MAX_THREADS; i++) {
        th[i].state = K_UNUSED;
        th[i].fn = 0;
        th[i].arg = 0;
        th[i].jn = 0;
        th[i].wait_lock = -1;
        th[i].wcond = -1;
        th[i].cond_retry = -1;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        lk[i].used = 0;
        lk[i].owner = K_TID_NONE;
        lk[i].qn = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        cd[i].used = 0;
        cd[i].qn = 0;
    }
    rq_head = 0;
    rq_count = 0;
    cur = K_TID_NONE;
    in_step = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    if (fn == NULL) return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (th[i].state == K_UNUSED || th[i].state == K_EXITED) {
            th[i].state = K_READY;
            th[i].fn = fn;
            th[i].arg = arg;
            th[i].jn = 0;
            th[i].wait_lock = -1;
            th[i].wcond = -1;
            th[i].cond_retry = -1;
            rq_push(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return th[tid].state;
}

int k_current(void)
{
    return cur;
}

/* ---------------- scheduling ---------------- */
int k_run(int max_steps)
{
    if (max_steps < 0) return -1;
    int steps = 0;
    while (steps < max_steps) {
        int tid;
        if (rq_pop(&tid) != 0) break;   /* no READY thread: stop */
        cur = tid;
        in_step = 1;
        th[tid].fn(th[tid].arg);
        in_step = 0;
        cur = K_TID_NONE;
        steps++;
        /* A thread that simply returns (or yielded) stays READY and goes to
         * the back of the queue; a BLOCKED/EXITED thread is not requeued. */
        if (th[tid].state == K_READY) rq_push(tid);
    }
    return steps;
}

void k_yield(void)
{
    /* No-op by design: while a thread runs it is dequeued from READY, and at
     * the end of the step it is re-enqueued at the back — exactly the effect
     * of "go to the back of the queue". Outside a step: no effect. */
}

void k_exit(void)
{
    if (!in_step || cur < 0) return;
    int t = cur;
    th[t].state = K_EXITED;
    /* Wake every thread blocked in k_join(t), in join (FIFO) order. */
    for (int i = 0; i < th[t].jn; i++)
        make_ready(th[t].joiners[i]);
    th[t].jn = 0;
}

int k_join(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS) return -K_EINVAL;
    if (!in_step) return -K_EINVAL;         /* needs a stepping context, even if target exited */
    if (tid == cur) return -K_EINVAL;       /* joining self is always denied */
    if (th[tid].state == K_EXITED) return 0;
    if (q_find(th[tid].joiners, th[tid].jn, cur) < 0)
        q_push_back(th[tid].joiners, &th[tid].jn, cur);
    th[cur].state = K_BLOCKED;
    return K_PENDING;
}

/* ---------------- locks ---------------- */
int k_lock_create(void)
{
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!lk[i].used) {
            lk[i].used = 1;
            lk[i].owner = K_TID_NONE;
            lk[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !lk[lock].used) return -K_EINVAL;
    if (!in_step) return -K_EINVAL;
    if (lk[lock].owner == cur) return 0;    /* retry after ownership transfer */
    if (lk[lock].owner == K_TID_NONE) {     /* free: take it, but never barge past queued waiters (§5.4) */
        if (lk[lock].qn > 0) {              /* ownership already handed off to the queue front */
            th[cur].state = K_BLOCKED;      /* wait for the handoff to complete, like any waiter */
            return K_PENDING;
        }
        lk[lock].owner = cur;
        return 0;
    }
    if (q_find(lk[lock].q, lk[lock].qn, cur) < 0)
        q_push_back(lk[lock].q, &lk[lock].qn, cur);
    th[cur].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !lk[lock].used) return -K_EINVAL;
    if (!in_step) return -K_EINVAL;
    if (lk[lock].owner != cur) return -K_EPERM;  /* not owner (incl. released/never held) */
    /* Clear ownership first so the hand-off below is not blocked by the
     * "already owned" guard in lock_grant_front (§5.3). */
    lk[lock].owner = K_TID_NONE;
    lock_release_internal(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !lk[lock].used) return -K_EINVAL;
    if (lk[lock].owner != K_TID_NONE || lk[lock].qn > 0) return -K_EBUSY;
    lk[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !lk[lock].used) return K_TID_NONE;
    return lk[lock].owner;
}

/* ---------------- condition variables ---------------- */
int k_cond_create(void)
{
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!cd[i].used) {
            cd[i].used = 1;
            cd[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    if (cond < 0 || cond >= K_MAX_CONDS || !cd[cond].used) return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !lk[lock].used) return -K_EINVAL;
    if (!in_step) return -K_EINVAL;
    /* Retry after being signalled and re-obtaining the lock: complete. */
    if (th[cur].cond_retry == cond) {
        th[cur].cond_retry = -1;
        return 0;                           /* lock is held again on return */
    }
    /* Already woken off this cond and queued on the lock, still waiting for the
     * owner to release: stay blocked. The release will hand the lock to us (we
     * are at the queue front) and set cond_retry. */
    if (th[cur].wcond == cond)
        return K_PENDING;                   /* cond queue entry already removed */
    if (lk[lock].owner != cur) return -K_EINVAL;  /* caller must hold the lock */
    /* First wait: enqueue on the cond FIFO, block the caller BEFORE releasing
     * the lock, then release the lock per the normal hand-off rule. Blocking
     * first matters: the release can wake the next lock waiter, whose step may
     * signal/broadcast this cond; the woken path must see us still BLOCKED. */
    if (q_find(cd[cond].q, cd[cond].qn, cur) < 0)
        q_push_back(cd[cond].q, &cd[cond].qn, cur);
    th[cur].wait_lock = lock;
    th[cur].state = K_BLOCKED;
    /* Release per §5.3: we are the owner, so clear ownership first, then hand
     * the lock to the longest waiter (if any) — never free it outright while
     * the queue is non-empty. */
    lk[lock].owner = K_TID_NONE;
    lock_release_internal(lock);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    if (cond < 0 || cond >= K_MAX_CONDS || !cd[cond].used) return -K_EINVAL;
    if (cd[cond].qn == 0) return 0;         /* nothing to wake; not remembered */
    int w = q_pop_front(cd[cond].q, &cd[cond].qn);
    int lock = th[w].wait_lock;
    q_push_front(lk[lock].q, &lk[lock].qn, w);    /* head of the lock's queue (§6.10) */
    th[w].wcond = cond;
    lock_grant_front(lock);                 /* takes it now if the lock is free */
    return 0;
}

int k_cond_broadcast(int cond)
{
    if (cond < 0 || cond >= K_MAX_CONDS || !cd[cond].used) return -K_EINVAL;
    int ws[K_MAX_THREADS];
    int wn = 0;
    while (cd[cond].qn > 0) {
        int w = q_pop_front(cd[cond].q, &cd[cond].qn);
        th[w].wcond = cond;
        ws[wn++] = w;                       /* FIFO order of the cond queue */
    }
    /* Move all waiters, as an order-preserving block, to the front of their
     * lock's queue (insert back-to-front so the longest waiter ends first). */
    for (int i = wn - 1; i >= 0; i--) {
        int lock = th[ws[i]].wait_lock;
        q_push_front(lk[lock].q, &lk[lock].qn, ws[i]);
    }
    /* If a lock is free, only its queue front acquires it; the rest stay
     * BLOCKED in queue — a later-woken thread can never overtake. */
    for (int i = 0; i < wn; i++)
        lock_grant_front(th[ws[i]].wait_lock);
    return 0;
}

int k_cond_destroy(int cond)
{
    if (cond < 0 || cond >= K_MAX_CONDS || !cd[cond].used) return -K_EINVAL;
    if (cd[cond].qn > 0) return -K_EBUSY;
    cd[cond].used = 0;
    return 0;
}
