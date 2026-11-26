/*
 * kernel.c - a deterministic cooperative kernel.
 *
 * There is no real concurrency: k_run() drives the system by executing
 * scheduling steps. One step invokes one READY thread function once. All
 * bookkeeping lives in fixed static tables; no allocation, no threads, no
 * signals.
 *
 * Scheduling
 * ----------
 * Every thread carries a monotonically increasing "ready_seq" stamp, assigned
 * whenever it becomes READY. The thread that runs next is the READY one with
 * the smallest stamp (i.e. ready the longest); ties are broken by the lower
 * tid. Returning from the thread function or calling k_yield() gives the
 * caller a fresh (largest) stamp, which is the back of the ready queue.
 *
 * Locks
 * -----
 * A lock has an owner (or K_TID_NONE) and a FIFO queue of waiting tids.
 * Release performs a direct handoff: ownership is transferred to the
 * longest-waiting queued thread at once, so a merely-READY thread can never
 * overtake it.
 *
 * Condition variables
 * -------------------
 * A waiter is queued on the condition. Signal moves the longest-waiting
 * waiter (broadcast: every waiter, in FIFO order) to the FRONT of the wait
 * queue of the lock that waiter passed to k_cond_wait, and marks it READY.
 * The waiter's k_cond_wait() call is then retried: it returns 0 once it owns
 * the lock again, and until then it re-blocks while keeping its place at the
 * front of the lock's queue.
 *
 * Blocking protocol
 * -----------------
 * k_lock_acquire / k_cond_wait / k_join return K_PENDING when they cannot
 * complete. The thread records which call is pending ("pc"/"plock"...) so a
 * subsequent, identical call is recognised as the retry of that same request
 * and reports completion.
 */

#include "kernel.h"

/* Pending blocking call kind. */
#define PC_NONE 0
#define PC_ACQ  1
#define PC_COND 2
#define PC_JOIN 3

/* Where a non-runnable thread sits. */
#define BT_NONE 0
#define BT_LOCK 1
#define BT_COND 2
#define BT_JOIN 3

typedef struct {
    int           state;     /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn   fn;
    void         *arg;
    unsigned long ready_seq; /* age stamp: smaller == ready for longer  */
    int           in_call;   /* 1 while the kernel is invoking fn       */

    int           pc;        /* PC_*: the blocking call in progress     */
    int           plock;     /* lock of a pending acquire / cond_wait   */
    int           pcond;     /* condition of a pending cond_wait        */
    int           pjoin;     /* target tid of a pending join            */

    int           btype;     /* BT_*: queue the thread currently sits on */
    int           bhandle;   /* handle of that queue                     */
} thread_slot;

typedef struct {
    int created;
    int owner;                      /* tid, or K_TID_NONE */
    int waiters[K_MAX_THREADS];     /* FIFO of waiting tids */
    int nwait;
} lock_slot;

typedef struct {
    int created;
    int waiters[K_MAX_THREADS];     /* FIFO of waiting tids */
    int nwait;
} cond_slot;

static thread_slot g_threads[K_MAX_THREADS];
static lock_slot   g_locks[K_MAX_LOCKS];
static cond_slot   g_conds[K_MAX_CONDS];

static unsigned long g_seq;              /* source of ready-age stamps */
static int g_current = K_TID_NONE;       /* thread being invoked, or NONE */

/* ---------- FIFO queue helpers ------------------------------------ */

static void q_push_back(int *q, int *n, int tid) {
    q[*n] = tid;
    (*n)++;
}

static int q_pop_front(int *q, int *n) {
    int i, t;
    if (*n <= 0) {
        return -1;
    }
    t = q[0];
    for (i = 1; i < *n; i++) {
        q[i - 1] = q[i];
    }
    (*n)--;
    return t;
}

static void q_push_front(int *q, int *n, int tid) {
    int i;
    for (i = *n; i > 0; i--) {
        q[i] = q[i - 1];
    }
    q[0] = tid;
    (*n)++;
}

static void q_remove(int *q, int *n, int tid) {
    int i, k;
    for (i = 0; i < *n; i++) {
        if (q[i] == tid) {
            for (k = i + 1; k < *n; k++) {
                q[k - 1] = q[k];
            }
            (*n)--;
            return;
        }
    }
}

/* ---------- state helpers ----------------------------------------- */

static int lock_ok(int h) {
    return h >= 0 && h < K_MAX_LOCKS && g_locks[h].created;
}

static int cond_ok(int h) {
    return h >= 0 && h < K_MAX_CONDS && g_conds[h].created;
}

static void clear_pending(thread_slot *t) {
    t->pc = PC_NONE;
    t->plock = -1;
    t->pcond = -1;
    t->pjoin = -1;
    t->btype = BT_NONE;
    t->bhandle = -1;
}

static void make_ready(int tid) {
    g_threads[tid].state = K_READY;
    g_threads[tid].ready_seq = ++g_seq;
}

/* Remove a thread from whatever queue it currently occupies. */
static void detach_queue(int tid) {
    int h = g_threads[tid].bhandle;
    if (g_threads[tid].btype == BT_LOCK) {
        if (lock_ok(h)) {
            q_remove(g_locks[h].waiters, &g_locks[h].nwait, tid);
        }
    } else if (g_threads[tid].btype == BT_COND) {
        if (cond_ok(h)) {
            q_remove(g_conds[h].waiters, &g_conds[h].nwait, tid);
        }
    }
    g_threads[tid].btype = BT_NONE;
    g_threads[tid].bhandle = -1;
}

/* Put the thread to sleep on a lock's FIFO queue (without duplicating an
 * existing entry for the same lock). */
static void attach_lock_queue(int tid, int lock) {
    if (g_threads[tid].btype == BT_LOCK && g_threads[tid].bhandle == lock) {
        return;                             /* already queued here */
    }
    if (g_threads[tid].btype != BT_NONE) {
        detach_queue(tid);
    }
    g_threads[tid].btype = BT_LOCK;
    g_threads[tid].bhandle = lock;
    q_push_back(g_locks[lock].waiters, &g_locks[lock].nwait, tid);
}

/* Release the lock held by its current owner. The longest-waiting queued
 * thread receives ownership directly (no barging); otherwise the lock is
 * simply freed. */
static void lock_handoff(int lock) {
    int w;
    if (g_locks[lock].nwait > 0) {
        w = q_pop_front(g_locks[lock].waiters, &g_locks[lock].nwait);
        g_locks[lock].owner = w;
        /* t->pc / t->plock are kept: the retried call must return 0 now. */
        g_threads[w].btype = BT_NONE;
        g_threads[w].bhandle = -1;
        make_ready(w);
    } else {
        g_locks[lock].owner = K_TID_NONE;
    }
}

/* The READY thread that has been ready the longest; ties -> lower tid. */
static int pick_ready(void) {
    int i, best = K_TID_NONE;
    unsigned long best_seq = 0;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state != K_READY || g_threads[i].in_call) {
            continue;
        }
        if (best == K_TID_NONE || g_threads[i].ready_seq < best_seq) {
            best = i;
            best_seq = g_threads[i].ready_seq;
        }
    }
    return best;
}

/* ---------- public API -------------------------------------------- */

void k_init(void) {
    int i, j;
    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].state = K_UNUSED;
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_threads[i].ready_seq = 0;
        g_threads[i].in_call = 0;
        clear_pending(&g_threads[i]);
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].created = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].nwait = 0;
        for (j = 0; j < K_MAX_THREADS; j++) {
            g_locks[i].waiters[j] = -1;
        }
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].created = 0;
        g_conds[i].nwait = 0;
        for (j = 0; j < K_MAX_THREADS; j++) {
            g_conds[i].waiters[j] = -1;
        }
    }
    g_seq = 0;
    g_current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int i, tid = K_TID_NONE;
    if (fn == NULL) {
        return K_TID_NONE;
    }
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_UNUSED || g_threads[i].state == K_EXITED) {
            tid = i;
            break;
        }
    }
    if (tid == K_TID_NONE) {
        return K_TID_NONE;
    }
    g_threads[tid].fn = fn;
    g_threads[tid].arg = arg;
    g_threads[tid].in_call = 0;
    clear_pending(&g_threads[tid]);
    g_threads[tid].state = K_READY;
    g_threads[tid].ready_seq = ++g_seq;
    return tid;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) {
        return K_UNUSED;
    }
    return g_threads[tid].state;
}

int k_current(void) {
    return g_current;
}

int k_run(int max_steps) {
    int steps = 0;
    int saved = g_current;

    if (max_steps < 0) {
        return -1;
    }

    while (steps < max_steps) {
        int t = pick_ready();
        if (t == K_TID_NONE) {
            break;                          /* nothing runnable left */
        }
        g_threads[t].in_call = 1;
        g_current = t;

        g_threads[t].fn(g_threads[t].arg);

        g_threads[t].in_call = 0;
        g_current = saved;
        if (g_threads[t].state == K_READY) {
            /* returned normally (or yielded): back of the ready queue */
            g_threads[t].ready_seq = ++g_seq;
        }
        steps++;
    }

    g_current = saved;
    return steps;
}

void k_yield(void) {
    int c = g_current;
    if (c == K_TID_NONE) {
        return;
    }
    if (g_threads[c].state == K_READY) {
        g_threads[c].ready_seq = ++g_seq;   /* the back of the queue */
    }
}

void k_exit(void) {
    int c = g_current;
    int i;

    if (c == K_TID_NONE) {
        return;                             /* outside a step: no effect */
    }

    detach_queue(c);
    clear_pending(&g_threads[c]);
    g_threads[c].in_call = 0;
    g_threads[c].state = K_EXITED;

    /* wake everyone blocked on joining this thread */
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_BLOCKED &&
            g_threads[i].pc == PC_JOIN &&
            g_threads[i].pjoin == c) {
            g_threads[i].btype = BT_NONE;
            g_threads[i].bhandle = -1;
            make_ready(i);
        }
    }
}

int k_join(int tid) {
    int c = g_current;
    thread_slot *t;

    if (c == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (tid < 0 || tid >= K_MAX_THREADS) {
        return -K_EINVAL;
    }
    if (tid == c) {
        return -K_EINVAL;
    }
    if (g_threads[tid].state == K_UNUSED) {
        return -K_EINVAL;
    }

    t = &g_threads[c];
    if (g_threads[tid].state == K_EXITED) {
        if (t->pc == PC_JOIN && t->pjoin == tid) {
            clear_pending(t);
        }
        return 0;
    }

    if (t->btype != BT_NONE && t->btype != BT_JOIN) {
        detach_queue(c);
    }
    t->pc = PC_JOIN;
    t->pjoin = tid;
    t->btype = BT_JOIN;
    t->bhandle = tid;
    t->state = K_BLOCKED;
    return K_PENDING;
}

/* ---------- locks -------------------------------------------------- */

int k_lock_create(void) {
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].created) {
            g_locks[i].created = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].nwait = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    int c = g_current;
    thread_slot *t;

    if (c == K_TID_NONE || !lock_ok(lock)) {
        return -K_EINVAL;
    }

    t = &g_threads[c];

    /* Already ours. This also covers the retry of an acquire that the kernel
     * completed by handing us ownership while we were queued (including a
     * waiter that a signal moved to the head of this lock's queue). */
    if (g_locks[lock].owner == c) {
        if (t->pc != PC_NONE) {
            clear_pending(t);
        }
        return 0;
    }

    if (g_locks[lock].owner == K_TID_NONE) {
        g_locks[lock].owner = c;
        return 0;
    }

    /* Held: block, queueing in FIFO order (keeping an existing place if the
     * thread was already parked on this lock, e.g. as a signalled waiter). */
    attach_lock_queue(c, lock);
    t->pc = PC_ACQ;
    t->plock = lock;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    int c = g_current;

    if (!lock_ok(lock)) {
        return -K_EINVAL;
    }
    if (c == K_TID_NONE || g_locks[lock].owner != c) {
        return -K_EPERM;
    }
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (!lock_ok(lock)) {
        return -K_EINVAL;
    }
    if (g_locks[lock].owner != K_TID_NONE || g_locks[lock].nwait > 0) {
        return -K_EBUSY;
    }
    g_locks[lock].created = 0;
    g_locks[lock].owner = K_TID_NONE;
    g_locks[lock].nwait = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_ok(lock)) {
        return K_TID_NONE;
    }
    return g_locks[lock].owner;
}

/* ---------- condition variables ------------------------------------ */

int k_cond_create(void) {
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].created) {
            g_conds[i].created = 1;
            g_conds[i].nwait = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    int c = g_current;
    thread_slot *t;

    if (c == K_TID_NONE || !cond_ok(cond) || !lock_ok(lock)) {
        return -K_EINVAL;
    }

    t = &g_threads[c];

    /* Retry of our own wait on this same condition and lock. */
    if (t->pc == PC_COND && t->pcond == cond && t->plock == lock) {
        if (g_locks[lock].owner == c) {
            clear_pending(t);               /* lock is ours again */
            return 0;
        }
        /* Not handed the lock yet: keep our place at the queue front. */
        t->state = K_BLOCKED;
        return K_PENDING;
    }

    if (g_locks[lock].owner != c) {
        return -K_EINVAL;                   /* must own the lock */
    }

    t->pc = PC_COND;
    t->pcond = cond;
    t->plock = lock;

    /* Release the lock (handing it to the next queued thread, if any), then
     * block on the condition. */
    detach_queue(c);
    lock_handoff(lock);

    t->btype = BT_COND;
    t->bhandle = cond;
    t->state = K_BLOCKED;
    q_push_back(g_conds[cond].waiters, &g_conds[cond].nwait, c);
    return K_PENDING;
}

/* Move the given waiters (FIFO order) to the front of the lock queue each one
 * waited on. They are inserted back-to-front so the arriving block keeps the
 * waiters' FIFO order. */
static void move_waiters_to_lock_front(const int *order, int n) {
    int i, lock;
    for (i = 0; i < n; i++) {
        int w = order[i];
        lock = g_threads[w].plock;
        g_threads[w].btype = BT_LOCK;
        g_threads[w].bhandle = (lock_ok(lock) ? lock : K_HANDLE_NONE);
        make_ready(w);
    }
    for (i = n - 1; i >= 0; i--) {
        int w = order[i];
        lock = g_threads[w].plock;
        if (lock_ok(lock)) {
            q_push_front(g_locks[lock].waiters, &g_locks[lock].nwait, w);
        }
    }
}

int k_cond_signal(int cond) {
    int order[K_MAX_THREADS];
    int n = 0;

    if (!cond_ok(cond) || g_conds[cond].nwait == 0) {
        return 0;                           /* no waiter: nothing to do */
    }
    order[n++] = q_pop_front(g_conds[cond].waiters, &g_conds[cond].nwait);
    move_waiters_to_lock_front(order, n);
    return 0;
}

int k_cond_broadcast(int cond) {
    int order[K_MAX_THREADS];
    int n = 0;

    if (!cond_ok(cond)) {
        return 0;
    }
    while (g_conds[cond].nwait > 0 && n < K_MAX_THREADS) {
        order[n++] = q_pop_front(g_conds[cond].waiters, &g_conds[cond].nwait);
    }
    move_waiters_to_lock_front(order, n);
    return 0;
}

int k_cond_destroy(int cond) {
    if (!cond_ok(cond)) {
        return -K_EINVAL;
    }
    if (g_conds[cond].nwait > 0) {
        return -K_EBUSY;
    }
    g_conds[cond].created = 0;
    g_conds[cond].nwait = 0;
    return 0;
}
