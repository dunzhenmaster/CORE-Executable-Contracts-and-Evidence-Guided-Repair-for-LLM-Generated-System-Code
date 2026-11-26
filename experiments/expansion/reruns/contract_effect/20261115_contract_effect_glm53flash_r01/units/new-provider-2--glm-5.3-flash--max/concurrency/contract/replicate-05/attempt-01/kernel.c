#include "kernel.h"

/*
 * Deterministic cooperative kernel implementing contract.md.
 *
 * All bookkeeping lives in fixed tables / statics: no system allocator, no
 * threads, no signals, no atomics or barriers, no filesystem access.
 *
 * Scheduling: FIFO by the sequence stamp each thread receives when it last
 * became READY (spawn, post-step requeue, yield, unblock). Stamps are unique,
 * so the contract's "ties break to the lower tid" reduces to scan order.
 *
 * Blocking protocol (§4): a blocking call that cannot complete puts the caller
 * in BLOCKED and returns K_PENDING; the kernel re-invokes the thread later and
 * the call is retried. Retries are recognized as follows:
 *   - k_lock_acquire: the retrying thread is already the owner (§5.3 hands
 *     ownership at release time), so acquire returns 0.
 *   - k_join: the target has reached K_EXITED, so join returns 0.
 *   - k_cond_wait: the thread carries a pending-wakeup stamp (wake_cond) set
 *     when signal/broadcast moved it out of the condition queue; once it holds
 *     the lock again (§6.9) the retry returns 0.
 */

struct k_thread {
    k_thread_fn fn;          /* invoked once per step */
    void *arg;
    int state;               /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    unsigned long ready_seq; /* stamp of the last transition to READY */
    int wake_cond;           /* cond handle with pending wakeup, K_HANDLE_NONE if none */
    int wait_lock;           /* lock a condition waiter must re-acquire */
    int lk_next;             /* link inside a lock wait queue */
    int cq_next;             /* link inside a condition wait queue */
    int join_next;           /* link inside a target's join-waiter list */
    int join_head;           /* threads blocked in k_join(this tid) */
    int join_tail;
};

static struct k_thread thr[K_MAX_THREADS];

struct k_lock_obj {
    int used;
    int owner;               /* tid or K_TID_NONE */
    int q_head;              /* FIFO wait queue of tids */
    int q_tail;
};

static struct k_lock_obj lks[K_MAX_LOCKS];

struct k_cond_obj {
    int used;
    int q_head;              /* FIFO wait queue of tids */
    int q_tail;
};

static struct k_cond_obj cds[K_MAX_CONDS];

static int cur;                   /* tid being invoked; K_TID_NONE outside a step */
static unsigned long seq_counter; /* source of monotonic READY stamps */

static int in_step(void)
{
    return cur != K_TID_NONE;
}

static int lock_ok(int l)
{
    return l >= 0 && l < K_MAX_LOCKS && lks[l].used;
}

static int cond_ok(int c)
{
    return c >= 0 && c < K_MAX_CONDS && cds[c].used;
}

static void make_ready(int t)
{
    thr[t].state = K_READY;
    thr[t].ready_seq = ++seq_counter;
}

/* ---- lock wait queues (FIFO, linked through thr[].lk_next) ---- */

static void lq_push_back(int l, int t)
{
    thr[t].lk_next = -1;
    if (lks[l].q_tail < 0) {
        lks[l].q_head = t;
    } else {
        thr[lks[l].q_tail].lk_next = t;
    }
    lks[l].q_tail = t;
}

static void lq_push_front(int l, int t)
{
    thr[t].lk_next = lks[l].q_head;
    if (lks[l].q_head < 0) {
        lks[l].q_tail = t;
    }
    lks[l].q_head = t;
}

static int lq_pop(int l)
{
    int t = lks[l].q_head;
    if (t < 0) {
        return K_TID_NONE;
    }
    lks[l].q_head = thr[t].lk_next;
    if (lks[l].q_head < 0) {
        lks[l].q_tail = -1;
    }
    thr[t].lk_next = -1;
    return t;
}

static int lq_has(int l, int t)
{
    int x;
    for (x = lks[l].q_head; x >= 0; x = thr[x].lk_next) {
        if (x == t) {
            return 1;
        }
    }
    return 0;
}

/* ---- condition wait queues (FIFO, linked through thr[].cq_next) ---- */

static void cq_push_back(int c, int t)
{
    thr[t].cq_next = -1;
    if (cds[c].q_tail < 0) {
        cds[c].q_head = t;
    } else {
        thr[cds[c].q_tail].cq_next = t;
    }
    cds[c].q_tail = t;
}

static int cq_pop(int c)
{
    int t = cds[c].q_head;
    if (t < 0) {
        return K_TID_NONE;
    }
    cds[c].q_head = thr[t].cq_next;
    if (cds[c].q_head < 0) {
        cds[c].q_tail = -1;
    }
    thr[t].cq_next = -1;
    return t;
}

static int cq_has(int c, int t)
{
    int x;
    for (x = cds[c].q_head; x >= 0; x = thr[x].cq_next) {
        if (x == t) {
            return 1;
        }
    }
    return 0;
}

/* ---- join-waiter lists (one FIFO list per target tid) ---- */

static void jl_push_back(int target, int t)
{
    thr[t].join_next = -1;
    if (thr[target].join_tail < 0) {
        thr[target].join_head = t;
    } else {
        thr[thr[target].join_tail].join_next = t;
    }
    thr[target].join_tail = t;
}

static int jl_has(int target, int t)
{
    int x;
    for (x = thr[target].join_head; x >= 0; x = thr[x].join_next) {
        if (x == t) {
            return 1;
        }
    }
    return 0;
}

static int jl_pop(int target)
{
    int t = thr[target].join_head;
    if (t < 0) {
        return K_TID_NONE;
    }
    thr[target].join_head = thr[t].join_next;
    if (thr[target].join_head < 0) {
        thr[target].join_tail = -1;
    }
    thr[t].join_next = -1;
    return t;
}

/* The current thread owns lock l and gives it up (§5.3): hand ownership
 * directly to the longest-waiting queued thread (which becomes READY and
 * whose acquire retry will return 0), otherwise clear the owner. */
static void release_owned_lock(int l)
{
    int h = lq_pop(l);
    if (h != K_TID_NONE) {
        lks[l].owner = h;
        make_ready(h);
    } else {
        lks[l].owner = K_TID_NONE;
    }
}

/* ---- threads ---- */

void k_init(void)
{
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        thr[i].fn = NULL;
        thr[i].arg = NULL;
        thr[i].state = K_UNUSED;
        thr[i].ready_seq = 0;
        thr[i].wake_cond = K_HANDLE_NONE;
        thr[i].wait_lock = K_HANDLE_NONE;
        thr[i].lk_next = -1;
        thr[i].cq_next = -1;
        thr[i].join_next = -1;
        thr[i].join_head = -1;
        thr[i].join_tail = -1;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        lks[i].used = 0;
        lks[i].owner = K_TID_NONE;
        lks[i].q_head = -1;
        lks[i].q_tail = -1;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        cds[i].used = 0;
        cds[i].q_head = -1;
        cds[i].q_tail = -1;
    }
    cur = K_TID_NONE;
    seq_counter = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;
    if (fn == NULL) {
        return K_TID_NONE;
    }
    /* Exited slots are reusable (§1); lowest free tid wins. */
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (thr[i].state == K_UNUSED || thr[i].state == K_EXITED) {
            thr[i].fn = fn;
            thr[i].arg = arg;
            thr[i].wake_cond = K_HANDLE_NONE;
            thr[i].wait_lock = K_HANDLE_NONE;
            thr[i].lk_next = -1;
            thr[i].cq_next = -1;
            thr[i].join_next = -1;
            thr[i].join_head = -1;
            thr[i].join_tail = -1;
            thr[i].state = K_READY;
            thr[i].ready_seq = ++seq_counter;
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS) {
        return K_UNUSED;
    }
    return thr[tid].state;
}

int k_current(void)
{
    return cur;
}

int k_run(int max_steps)
{
    int steps = 0;
    if (max_steps < 0) {
        return -1;
    }
    while (steps < max_steps) {
        int best = -1;
        int i;
        /* Longest-READY thread first; equal stamps would fall to lower tid. */
        for (i = 0; i < K_MAX_THREADS; i++) {
            if (thr[i].state != K_READY) {
                continue;
            }
            if (best < 0 || thr[i].ready_seq < thr[best].ready_seq) {
                best = i;
            }
        }
        if (best < 0) {
            break; /* no READY thread: blocked ones need a READY waker */
        }
        cur = best;
        thr[best].fn(thr[best].arg);
        cur = K_TID_NONE;
        steps++;
        /* Normal return (or yield): back of the READY queue. A thread that
         * blocked (K_BLOCKED) or exited (K_EXITED) is left as it is. */
        if (thr[best].state == K_READY) {
            make_ready(best);
        }
    }
    return steps;
}

void k_yield(void)
{
    /* In-step: immediately to the back of the READY queue (§2). Outside a
     * step, or after the caller blocked, no effect. A normal function return
     * requeues anyway, so this is compatible with both endings of a step. */
    if (in_step() && thr[cur].state == K_READY) {
        make_ready(cur);
    }
}

void k_exit(void)
{
    int t;
    if (!in_step()) {
        return; /* no effect outside a step (§2) */
    }
    t = cur;
    thr[t].state = K_EXITED;
    thr[t].fn = NULL;
    /* Wake every thread blocked in k_join(t), in the order they entered
     * join (§3): pop the FIFO list, stamping READY in that order. */
    while (thr[t].join_head >= 0) {
        int j = jl_pop(t);
        make_ready(j);
    }
    thr[t].wake_cond = K_HANDLE_NONE;
    thr[t].wait_lock = K_HANDLE_NONE;
}

int k_join(int tid)
{
    if (!in_step()) {
        return -K_EINVAL; /* even for an exited target (§14) */
    }
    if (tid < 0 || tid >= K_MAX_THREADS) {
        return -K_EINVAL;
    }
    if (tid == cur) {
        return -K_EINVAL;
    }
    if (thr[tid].state == K_UNUSED) {
        return -K_EINVAL; /* unknown tid */
    }
    if (thr[tid].state == K_EXITED) {
        return 0; /* already exited: immediate success in-step (§3/§14) */
    }
    if (!jl_has(tid, cur)) {
        jl_push_back(tid, cur);
    }
    thr[cur].state = K_BLOCKED;
    return K_PENDING;
}

/* ---- locks ---- */

int k_lock_create(void)
{
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!lks[i].used) {
            lks[i].used = 1;
            lks[i].owner = K_TID_NONE;
            lks[i].q_head = -1;
            lks[i].q_tail = -1;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    if (!in_step() || !lock_ok(lock)) {
        return -K_EINVAL; /* §5.2 / §14 */
    }
    if (lks[lock].owner == K_TID_NONE) {
        lks[lock].owner = cur;
        return 0;
    }
    if (lks[lock].owner == cur) {
        /* Already the owner: covers the §5.3 hand-over retry ("its acquire
         * retry returns 0") and keeps the §5.7 invariant (an owner never
         * sits in its own wait queue). */
        return 0;
    }
    if (!lq_has(lock, cur)) {
        lq_push_back(lock, cur); /* FIFO, never enqueued twice (§5.2) */
    }
    thr[cur].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!in_step() || !lock_ok(lock)) {
        return -K_EINVAL; /* §5.3 / §14 */
    }
    if (lks[lock].owner != cur) {
        return -K_EPERM; /* not the holder (incl. released/never held) */
    }
    release_owned_lock(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_ok(lock)) {
        return -K_EINVAL;
    }
    if (lks[lock].owner != K_TID_NONE || lks[lock].q_head >= 0) {
        return -K_EBUSY; /* owned or has queued waiters: state unchanged */
    }
    lks[lock].used = 0;
    lks[lock].owner = K_TID_NONE;
    lks[lock].q_head = -1;
    lks[lock].q_tail = -1;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_ok(lock)) {
        return K_TID_NONE;
    }
    return lks[lock].owner;
}

/* ---- condition variables ---- */

int k_cond_create(void)
{
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!cds[i].used) {
            cds[i].used = 1;
            cds[i].q_head = -1;
            cds[i].q_tail = -1;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    if (!in_step() || !cond_ok(cond) || !lock_ok(lock)) {
        return -K_EINVAL; /* §6.9 / §14 */
    }
    if (lks[lock].owner != cur) {
        return -K_EINVAL; /* caller must hold the lock; state unchanged */
    }
    if (thr[cur].wake_cond == cond) {
        /* Retry after signal/broadcast: we hold the lock again (§6.9/§6.10),
         * so the wait completes successfully while keeping the lock. */
        thr[cur].wake_cond = K_HANDLE_NONE;
        thr[cur].wait_lock = K_HANDLE_NONE;
        return 0;
    }
    /* First wait: join the cond's FIFO queue, then release the lock by the
     * §5.3 rules (hand over to the lock queue head), then block. */
    if (!cq_has(cond, cur)) {
        cq_push_back(cond, cur);
    }
    thr[cur].wait_lock = lock;
    release_owned_lock(lock);
    thr[cur].state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int w, l;
    if (!cond_ok(cond)) {
        return -K_EINVAL;
    }
    if (cds[cond].q_head < 0) {
        return 0; /* no waiter: no-op, nothing remembered (§6.10) */
    }
    w = cq_pop(cond); /* longest-waiting waiter */
    l = thr[w].wait_lock;
    thr[w].wake_cond = cond; /* its k_cond_wait retry will return 0 */
    lq_push_front(l, w);     /* to the FRONT of its lock's queue (§6.10) */
    if (lks[l].owner == K_TID_NONE) {
        /* Lock free: the woken thread takes ownership at once and becomes
         * READY; its wait retry returns 0 (§6.10). */
        int h = lq_pop(l);
        lks[l].owner = h;
        make_ready(h);
    }
    /* Otherwise it stays K_BLOCKED until the lock is released to it. */
    return 0;
}

int k_cond_broadcast(int cond)
{
    int tmp[K_MAX_THREADS];
    int n = 0;
    int i;
    if (!cond_ok(cond)) {
        return -K_EINVAL;
    }
    /* Detach every waiter in FIFO order. */
    while (cds[cond].q_head >= 0 && n < K_MAX_THREADS) {
        tmp[n++] = cq_pop(cond);
    }
    /* Prepend each to its lock's queue. Inserting from the back to the front
     * keeps the waiters' relative FIFO order at the queue head (§6.11). */
    for (i = n - 1; i >= 0; i--) {
        int l = thr[tmp[i]].wait_lock;
        thr[tmp[i]].wake_cond = cond;
        lq_push_front(l, tmp[i]);
    }
    /* A free lock goes to exactly one thread: the queue head, i.e. the
     * longest-waiting one; everyone else stays BLOCKED and queued, and no
     * later-woken thread may acquire first (§6.11). Waiters on other locks
     * are granted in cond-FIFO order. */
    for (i = 0; i < n; i++) {
        int t = tmp[i];
        int l = thr[t].wait_lock;
        if (lks[l].owner == K_TID_NONE && lks[l].q_head == t) {
            (void)lq_pop(l);
            lks[l].owner = t;
            make_ready(t);
        }
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_ok(cond)) {
        return -K_EINVAL;
    }
    if (cds[cond].q_head >= 0) {
        return -K_EBUSY; /* waiters present: state unchanged (§6.8) */
    }
    cds[cond].used = 0;
    cds[cond].q_head = -1;
    cds[cond].q_tail = -1;
    return 0;
}
