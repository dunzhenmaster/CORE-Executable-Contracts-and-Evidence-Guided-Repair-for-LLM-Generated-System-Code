/*
 * Deterministic cooperative kernel.
 *
 * There is no concurrency: the caller drives the system with k_run(), and one
 * step invokes one READY thread function once.  Every thread, lock and
 * condition variable lives in a fixed table owned by the kernel; no dynamic
 * allocation, threads or signals are used.
 */

#include "kernel.h"

/* ------------------------------------------------------------------ */
/* Internal representation                                            */
/* ------------------------------------------------------------------ */

/* Why a thread is blocked (meaningful only while its state is K_BLOCKED). */
#define WK_NONE 0 /* blocked on a condition variable                    */
#define WK_LOCK 1 /* waiting to be handed a lock                        */
#define WK_JOIN 2 /* waiting for another thread to exit                 */

typedef struct {
    int state;                    /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;
    unsigned long long ready_seq; /* age in the READY queue (small == older)   */
    int wait_kind;                /* WK_* */
    int wait_obj;                 /* lock handle (WK_LOCK) or tid (WK_JOIN)    */
    int cond_pending;             /* cond we were signalled on, or K_HANDLE_NONE */
    int cond_lock;                /* lock a condition wait is tied to          */
} kthread;

typedef struct {
    int used;
    int owner;                     /* tid, or K_TID_NONE */
    int waiters[K_MAX_THREADS];    /* FIFO: [0] is the longest waiting */
    int nw;
} klock;

typedef struct {
    int used;
    int waiters[K_MAX_THREADS];    /* FIFO: [0] is the longest waiting */
    int nw;
} kcond;

static kthread th[K_MAX_THREADS];
static klock locks[K_MAX_LOCKS];
static kcond conds[K_MAX_CONDS];

static int cur = K_TID_NONE;       /* thread being invoked, or none */
static unsigned long long seq_clock = 0;

/* ------------------------------------------------------------------ */
/* Small helpers                                                      */
/* ------------------------------------------------------------------ */

static int tid_valid(int tid) { return tid >= 0 && tid < K_MAX_THREADS; }

static int lock_valid(int l) {
    return l >= 0 && l < K_MAX_LOCKS && locks[l].used;
}

static int cond_valid(int c) {
    return c >= 0 && c < K_MAX_CONDS && conds[c].used;
}

/* Monotonic stamp: the smaller the stamp, the longer a thread has been READY. */
static unsigned long long next_seq(void) {
    seq_clock++;
    return seq_clock;
}

/* Put a thread at the back of the READY queue. */
static void make_ready(int t) {
    th[t].state = K_READY;
    th[t].ready_seq = next_seq();
}

static int queue_index(const int *q, int n, int tid) {
    int i;
    for (i = 0; i < n; i++) {
        if (q[i] == tid) return i;
    }
    return -1;
}

static void queue_remove_at(int *q, int *n, int i) {
    int j;
    for (j = i; j + 1 < *n; j++) q[j] = q[j + 1];
    (*n)--;
}

static void queue_push_back(int *q, int *n, int tid) {
    if (queue_index(q, *n, tid) >= 0) return;
    if (*n >= K_MAX_THREADS) return;
    q[*n] = tid;
    (*n)++;
}

static void queue_push_front(int *q, int *n, int tid) {
    int i;
    if (queue_index(q, *n, tid) >= 0) return;
    if (*n >= K_MAX_THREADS) return;
    for (i = *n; i > 0; i--) q[i] = q[i - 1];
    q[0] = tid;
    (*n)++;
}

/* Take a thread out of every lock and condition queue it may sit in. */
static void detach_from_queues(int tid) {
    int i, idx;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        idx = queue_index(locks[i].waiters, locks[i].nw, tid);
        if (idx >= 0) queue_remove_at(locks[i].waiters, &locks[i].nw, idx);
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        idx = queue_index(conds[i].waiters, conds[i].nw, tid);
        if (idx >= 0) queue_remove_at(conds[i].waiters, &conds[i].nw, idx);
    }
}

/* A released lock goes straight to its longest-waiting waiter, if any, so a
 * thread that is merely READY can never overtake it. */
static void lock_handoff(int l) {
    klock *L = &locks[l];
    if (L->nw > 0) {
        int w = L->waiters[0];
        queue_remove_at(L->waiters, &L->nw, 0);
        L->owner = w;
        if (th[w].state != K_READY) make_ready(w); /* a signalled waiter is */
                                                   /* already READY         */
    } else {
        L->owner = K_TID_NONE;
    }
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                          */
/* ------------------------------------------------------------------ */

void k_init(void) {
    int i, j;

    for (i = 0; i < K_MAX_THREADS; i++) {
        th[i].state = K_UNUSED;
        th[i].fn = NULL;
        th[i].arg = NULL;
        th[i].ready_seq = 0;
        th[i].wait_kind = WK_NONE;
        th[i].wait_obj = K_HANDLE_NONE;
        th[i].cond_pending = K_HANDLE_NONE;
        th[i].cond_lock = K_HANDLE_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].used = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].nw = 0;
        for (j = 0; j < K_MAX_THREADS; j++) locks[i].waiters[j] = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        conds[i].used = 0;
        conds[i].nw = 0;
        for (j = 0; j < K_MAX_THREADS; j++) conds[i].waiters[j] = K_TID_NONE;
    }
    cur = K_TID_NONE;
    seq_clock = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int t;

    if (fn == NULL) return K_TID_NONE;

    /* The lowest free slot; a slot left by an exited thread is reusable. */
    for (t = 0; t < K_MAX_THREADS; t++) {
        if (th[t].state == K_UNUSED || th[t].state == K_EXITED) break;
    }
    if (t == K_MAX_THREADS) return K_TID_NONE;

    th[t].fn = fn;
    th[t].arg = arg;
    th[t].wait_kind = WK_NONE;
    th[t].wait_obj = K_HANDLE_NONE;
    th[t].cond_pending = K_HANDLE_NONE;
    th[t].cond_lock = K_HANDLE_NONE;
    make_ready(t);
    return t;
}

int k_state(int tid) {
    if (!tid_valid(tid)) return K_UNUSED;
    return th[tid].state;
}

int k_current(void) { return cur; }

/* Oldest READY thread, ties broken by the lower tid (lowest wins the scan). */
static int pick_ready(void) {
    int t, best = K_TID_NONE;

    for (t = 0; t < K_MAX_THREADS; t++) {
        if (th[t].state != K_READY) continue;
        if (best < 0 || th[t].ready_seq < th[best].ready_seq) best = t;
    }
    return best;
}

int k_run(int max_steps) {
    int done = 0;

    if (max_steps < 0) return -1;

    while (done < max_steps) {
        int t = pick_ready();
        k_thread_fn fn;
        void *arg;

        if (t < 0) break; /* nothing runnable is left to wake anybody */

        cur = t;
        fn = th[t].fn;
        arg = th[t].arg;
        fn(arg);
        cur = K_TID_NONE;

        /* A thread that merely returned goes to the back of the queue. */
        if (th[t].state == K_READY) th[t].ready_seq = next_seq();

        done++;
    }
    return done;
}

void k_yield(void) {
    if (cur == K_TID_NONE) return;
    if (th[cur].state != K_READY) return;
    th[cur].ready_seq = next_seq();
}

void k_exit(void) {
    int t, u;

    if (cur == K_TID_NONE) return;

    t = cur;
    th[t].state = K_EXITED;
    th[t].wait_kind = WK_NONE;
    th[t].wait_obj = K_HANDLE_NONE;
    th[t].cond_pending = K_HANDLE_NONE;
    th[t].cond_lock = K_HANDLE_NONE;
    detach_from_queues(t);

    /* Everybody joining this thread can now complete. */
    for (u = 0; u < K_MAX_THREADS; u++) {
        if (th[u].state == K_BLOCKED && th[u].wait_kind == WK_JOIN &&
            th[u].wait_obj == t) {
            th[u].wait_kind = WK_NONE;
            th[u].wait_obj = K_HANDLE_NONE;
            make_ready(u);
        }
    }
}

int k_join(int tid) {
    if (!tid_valid(tid)) return -K_EINVAL;
    if (th[tid].state == K_UNUSED) return -K_EINVAL; /* unknown thread */
    if (cur != K_TID_NONE && tid == cur) return -K_EINVAL;
    if (th[tid].state == K_EXITED) return 0;         /* already gone */
    if (cur == K_TID_NONE) return -K_EINVAL;         /* nobody to block */

    th[cur].state = K_BLOCKED;
    th[cur].wait_kind = WK_JOIN;
    th[cur].wait_obj = tid;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* Locks                                                              */
/* ------------------------------------------------------------------ */

int k_lock_create(void) {
    int l;

    for (l = 0; l < K_MAX_LOCKS; l++) {
        if (!locks[l].used) break;
    }
    if (l == K_MAX_LOCKS) return K_HANDLE_NONE;

    locks[l].used = 1;
    locks[l].owner = K_TID_NONE;
    locks[l].nw = 0;
    return l;
}

int k_lock_acquire(int lock) {
    klock *L;

    if (!lock_valid(lock)) return -K_EINVAL;
    if (cur == K_TID_NONE) return -K_EINVAL;

    L = &locks[lock];

    /* Ownership may already have been handed to us while we were blocked. */
    if (L->owner == cur) {
        th[cur].wait_kind = WK_NONE;
        return 0;
    }
    /* Free lock, nobody queued: take it. */
    if (L->owner == K_TID_NONE && L->nw == 0) {
        L->owner = cur;
        th[cur].wait_kind = WK_NONE;
        return 0;
    }
    /* Free lock with waiters: only the longest-waiting one may take it; a
     * thread that is merely READY cannot barge in. */
    if (L->owner == K_TID_NONE && L->waiters[0] == cur) {
        queue_remove_at(L->waiters, &L->nw, 0);
        L->owner = cur;
        th[cur].wait_kind = WK_NONE;
        return 0;
    }

    queue_push_back(L->waiters, &L->nw, cur);
    th[cur].state = K_BLOCKED;
    th[cur].wait_kind = WK_LOCK;
    th[cur].wait_obj = lock;
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (!lock_valid(lock)) return -K_EINVAL;
    if (cur == K_TID_NONE || locks[lock].owner != cur) return -K_EPERM;

    th[cur].wait_kind = WK_NONE;
    th[cur].wait_obj = K_HANDLE_NONE;
    /* Giving the lock back ends any signal we were still holding on to. */
    if (th[cur].cond_pending != K_HANDLE_NONE && th[cur].cond_lock == lock)
        th[cur].cond_pending = K_HANDLE_NONE;

    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (!lock_valid(lock)) return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].nw > 0) return -K_EBUSY;

    locks[lock].used = 0;
    locks[lock].owner = K_TID_NONE;
    locks[lock].nw = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_valid(lock)) return K_TID_NONE;
    return locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* Condition variables                                                */
/* ------------------------------------------------------------------ */

int k_cond_create(void) {
    int c;

    for (c = 0; c < K_MAX_CONDS; c++) {
        if (!conds[c].used) break;
    }
    if (c == K_MAX_CONDS) return K_HANDLE_NONE;

    conds[c].used = 1;
    conds[c].nw = 0;
    return c;
}

/* Move a signalled waiter to the front of its lock queue and make it READY; it
 * keeps cond_pending set so its k_cond_wait() retry knows what it was woken
 * for, and receives the lock as soon as the owner releases it. */
static void cond_wake(int cond, int w) {
    int l = th[w].cond_lock;

    if (lock_valid(l)) queue_push_front(locks[l].waiters, &locks[l].nw, w);

    th[w].cond_pending = cond;
    if (th[w].state != K_READY) make_ready(w);
}

int k_cond_wait(int cond, int lock) {
    klock *L;

    if (!cond_valid(cond) || !lock_valid(lock)) return -K_EINVAL;
    if (cur == K_TID_NONE) return -K_EINVAL;

    L = &locks[lock];

    /* Signalled earlier: finish reacquiring the lock before returning. */
    if (th[cur].cond_pending == cond && th[cur].cond_lock == lock) {
        if (L->owner == cur) { /* the release already handed it to us */
            th[cur].cond_pending = K_HANDLE_NONE;
            return 0;
        }
        if (L->owner == K_TID_NONE && L->nw > 0 && L->waiters[0] == cur) {
            queue_remove_at(L->waiters, &L->nw, 0);
            L->owner = cur;
            th[cur].cond_pending = K_HANDLE_NONE;
            return 0;
        }
        th[cur].state = K_BLOCKED; /* keep our place in the lock queue */
        return K_PENDING;
    }

    /* A fresh wait may only be made by the owner of the lock. */
    if (L->owner != cur) return -K_EINVAL;

    /* Release the lock (with the usual non-barging handoff) and block. */
    th[cur].wait_kind = WK_NONE;
    th[cur].wait_obj = K_HANDLE_NONE;
    lock_handoff(lock);

    queue_push_back(conds[cond].waiters, &conds[cond].nw, cur);
    th[cur].state = K_BLOCKED;
    th[cur].cond_lock = lock;
    return K_PENDING;
}

int k_cond_signal(int cond) {
    if (!cond_valid(cond)) return 0;
    if (conds[cond].nw == 0) return 0; /* no waiter: nothing to remember */

    {
        int w = conds[cond].waiters[0]; /* longest waiting */
        queue_remove_at(conds[cond].waiters, &conds[cond].nw, 0);
        cond_wake(cond, w);
    }
    return 0;
}

int k_cond_broadcast(int cond) {
    kcond *C;
    int saved[K_MAX_THREADS];
    int n, i;

    if (!cond_valid(cond)) return 0;

    C = &conds[cond];
    n = C->nw;
    for (i = 0; i < n; i++) saved[i] = C->waiters[i];
    C->nw = 0;

    /* Walk backwards so the front of each lock queue ends up holding the
     * signalled waiters in their original FIFO order. */
    for (i = n - 1; i >= 0; i--) cond_wake(cond, saved[i]);
    return 0;
}

int k_cond_destroy(int cond) {
    if (!cond_valid(cond)) return -K_EINVAL;
    if (conds[cond].nw > 0) return -K_EBUSY;

    conds[cond].used = 0;
    conds[cond].nw = 0;
    return 0;
}
