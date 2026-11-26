#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in the fixed tables below; no allocation, no threads,
 * no signals, no atomics.
 */

#define PEND_NONE 0
#define PEND_LOCK 1
#define PEND_COND 2
#define PEND_JOIN 3

typedef struct {
    int state;              /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;
    unsigned long seq;      /* readiness age: smaller == READY longer */
    int qnext;              /* next tid in a condition or lock queue */
    int pending;            /* blocking operation being retried */
    int p_lock;             /* lock involved in the pending operation */
    int p_cond;             /* condition involved in the pending op */
    int p_cond_lock;        /* lock involved in the pending k_cond_wait */
    int cond_woken;         /* the pending k_cond_wait has been signalled */
    int p_join;             /* target tid of a pending join */
} kthread;

typedef struct {
    int used;
    int owner;
    int qhead, qtail;
} klock;

typedef struct {
    int used;
    int qhead, qtail;
} kcond;

static kthread g_threads[K_MAX_THREADS];
static klock g_locks[K_MAX_LOCKS];
static kcond g_conds[K_MAX_CONDS];
static unsigned long g_tick;
static int g_current;

/* ---------------------------------------------------------------- helpers */

static int valid_tid(int tid) {
    return tid >= 0 && tid < K_MAX_THREADS;
}

static int valid_lock(int h) {
    return h >= 0 && h < K_MAX_LOCKS && g_locks[h].used;
}

static int valid_cond(int h) {
    return h >= 0 && h < K_MAX_CONDS && g_conds[h].used;
}

static int q_pop_first(int *head, int *tail) {
    int t = *head;
    if (t == K_TID_NONE) return K_TID_NONE;
    *head = g_threads[t].qnext;
    if (*head == K_TID_NONE) *tail = K_TID_NONE;
    g_threads[t].qnext = K_TID_NONE;
    return t;
}

static void q_push_back(int *head, int *tail, int t) {
    g_threads[t].qnext = K_TID_NONE;
    if (*tail == K_TID_NONE) {
        *head = t;
        *tail = t;
    } else {
        g_threads[*tail].qnext = t;
        *tail = t;
    }
}

static void q_push_front(int *head, int *tail, int t) {
    g_threads[t].qnext = *head;
    *head = t;
    if (*tail == K_TID_NONE) *tail = t;
}

static int q_contains(int head, int t) {
    int cur;
    for (cur = head; cur != K_TID_NONE; cur = g_threads[cur].qnext)
        if (cur == t) return 1;
    return 0;
}

/* Make a blocked thread schedulable.  A thread that is already READY keeps
 * its position in the READY queue. */
static void make_ready(int tid) {
    if (!valid_tid(tid)) return;
    if (g_threads[tid].state == K_READY) return;
    if (g_threads[tid].state != K_BLOCKED) return;
    g_threads[tid].state = K_READY;
    g_threads[tid].seq = ++g_tick;
}

/* Give a free lock to the thread at the front of its wait queue, if any. */
static void lock_handoff(klock *l) {
    if (l->owner != K_TID_NONE) return;
    if (l->qhead == K_TID_NONE) return;
    {
        int f = q_pop_first(&l->qhead, &l->qtail);
        l->owner = f;
        make_ready(f);
    }
}

static int pick_ready(void) {
    int best = K_TID_NONE;
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state != K_READY) continue;
        if (best == K_TID_NONE) {
            best = i;
        } else if (g_threads[i].seq < g_threads[best].seq) {
            best = i;
        } else if (g_threads[i].seq == g_threads[best].seq && i < best) {
            best = i;
        }
    }
    return best;
}

/* ---------------------------------------------------------------- threads */

void k_init(void) {
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].state = K_UNUSED;
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_threads[i].seq = 0;
        g_threads[i].qnext = K_TID_NONE;
        g_threads[i].pending = PEND_NONE;
        g_threads[i].p_lock = K_HANDLE_NONE;
        g_threads[i].p_cond = K_HANDLE_NONE;
        g_threads[i].p_cond_lock = K_HANDLE_NONE;
        g_threads[i].cond_woken = 0;
        g_threads[i].p_join = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].qhead = K_TID_NONE;
        g_locks[i].qtail = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].qhead = K_TID_NONE;
        g_conds[i].qtail = K_TID_NONE;
    }
    g_tick = 0;
    g_current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int i;
    if (fn == NULL) return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_UNUSED || g_threads[i].state == K_EXITED)
            break;
    }
    if (i == K_MAX_THREADS) return K_TID_NONE;

    g_threads[i].state = K_READY;
    g_threads[i].fn = fn;
    g_threads[i].arg = arg;
    g_threads[i].qnext = K_TID_NONE;
    g_threads[i].pending = PEND_NONE;
    g_threads[i].p_lock = K_HANDLE_NONE;
    g_threads[i].p_cond = K_HANDLE_NONE;
    g_threads[i].p_cond_lock = K_HANDLE_NONE;
    g_threads[i].cond_woken = 0;
    g_threads[i].p_join = K_TID_NONE;
    g_threads[i].seq = ++g_tick;
    return i;
}

int k_state(int tid) {
    if (!valid_tid(tid)) return K_UNUSED;
    return g_threads[tid].state;
}

int k_current(void) {
    return g_current;
}

int k_run(int max_steps) {
    int steps = 0;
    if (max_steps < 0) return -1;

    while (steps < max_steps) {
        int tid = pick_ready();
        if (tid == K_TID_NONE) break;

        g_current = tid;
        g_threads[tid].fn(g_threads[tid].arg);
        g_current = K_TID_NONE;

        /* Returning from the function sends the thread to the back of the
         * READY queue (k_yield has the same observable effect because no
         * scheduling decision happens in between). */
        if (g_threads[tid].state == K_READY)
            g_threads[tid].seq = ++g_tick;

        steps++;
    }
    return steps;
}

void k_yield(void) {
    /* Deferring the re-queue until the step returns is equivalent: nothing
     * else can run before this thread's function returns. */
}

void k_exit(void) {
    int cur = g_current;
    int i;
    if (!valid_tid(cur)) return;
    if (g_threads[cur].state != K_READY) return;

    g_threads[cur].state = K_EXITED;
    g_threads[cur].pending = PEND_NONE;
    g_threads[cur].cond_woken = 0;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (i == cur) continue;
        if (g_threads[i].state == K_BLOCKED &&
            g_threads[i].pending == PEND_JOIN &&
            g_threads[i].p_join == cur) {
            g_threads[i].pending = PEND_NONE;
            make_ready(i);
        }
    }
}

int k_join(int tid) {
    int cur = g_current;
    kthread *t;

    if (!valid_tid(tid) || !valid_tid(cur) || tid == cur) return -K_EINVAL;
    if (g_threads[tid].state == K_UNUSED) return -K_EINVAL;

    t = &g_threads[cur];
    if (g_threads[tid].state == K_EXITED) {
        if (t->pending == PEND_JOIN && t->p_join == tid)
            t->pending = PEND_NONE;
        return 0;
    }

    t->pending = PEND_JOIN;
    t->p_join = tid;
    t->state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ locks */

int k_lock_create(void) {
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].qhead = K_TID_NONE;
            g_locks[i].qtail = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    int cur = g_current;
    klock *l;
    kthread *t;

    if (!valid_lock(lock)) return -K_EINVAL;
    if (!valid_tid(cur)) return -K_EINVAL;

    l = &g_locks[lock];
    t = &g_threads[cur];

    /* A free lock must not leave waiters behind; normalise defensively. */
    if (l->owner == K_TID_NONE && l->qhead != K_TID_NONE)
        lock_handoff(l);

    if (l->owner == cur) {
        if (t->pending == PEND_LOCK && t->p_lock == lock)
            t->pending = PEND_NONE;
        return 0;
    }

    if (l->owner == K_TID_NONE) {
        l->owner = cur;
        t->pending = PEND_NONE;
        return 0;
    }

    /* Held by someone else: queue up (or stay queued on a retry). */
    if (!(t->pending == PEND_LOCK && t->p_lock == lock) &&
        !q_contains(l->qhead, cur)) {
        q_push_back(&l->qhead, &l->qtail, cur);
    }
    t->pending = PEND_LOCK;
    t->p_lock = lock;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    int cur = g_current;
    klock *l;

    if (!valid_lock(lock)) return -K_EINVAL;

    l = &g_locks[lock];
    if (!valid_tid(cur) || l->owner != cur) return -K_EPERM;

    if (l->qhead != K_TID_NONE) {
        int f = q_pop_first(&l->qhead, &l->qtail);
        l->owner = f;
        make_ready(f);
    } else {
        l->owner = K_TID_NONE;
    }
    return 0;
}

int k_lock_destroy(int lock) {
    if (!valid_lock(lock)) return -K_EINVAL;
    if (g_locks[lock].owner != K_TID_NONE ||
        g_locks[lock].qhead != K_TID_NONE)
        return -K_EBUSY;

    g_locks[lock].used = 0;
    g_locks[lock].owner = K_TID_NONE;
    g_locks[lock].qhead = K_TID_NONE;
    g_locks[lock].qtail = K_TID_NONE;
    return 0;
}

int k_lock_owner(int lock) {
    if (!valid_lock(lock)) return K_TID_NONE;
    return g_locks[lock].owner;
}

/* ---------------------------------------------------- condition variables */

int k_cond_create(void) {
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].qhead = K_TID_NONE;
            g_conds[i].qtail = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    int cur = g_current;
    kthread *t;
    klock *l;
    kcond *c;

    if (!valid_cond(cond) || !valid_lock(lock)) return -K_EINVAL;
    if (!valid_tid(cur)) return -K_EINVAL;

    t = &g_threads[cur];
    l = &g_locks[lock];
    c = &g_conds[cond];

    if (t->cond_woken && t->p_cond == cond && t->p_cond_lock == lock) {
        /* Woken up: complete once the lock is owned again.  The woken flag is
         * kept separately from `pending` so that re-acquiring the lock on the
         * way back into this call cannot lose the signal. */
        if (l->owner == K_TID_NONE && l->qhead != K_TID_NONE)
            lock_handoff(l);
        if (l->owner == cur) {
            t->pending = PEND_NONE;
            t->cond_woken = 0;
            return 0;
        }
        /* Still waiting for the lock: stay queued on it (and take it at once
         * if it is already free and we are first in line). */
        if (!q_contains(l->qhead, cur)) {
            q_push_back(&l->qhead, &l->qtail, cur);
            if (l->owner == K_TID_NONE) {
                lock_handoff(l);
                if (l->owner == cur) {
                    t->pending = PEND_NONE;
                    t->cond_woken = 0;
                    return 0;
                }
            }
        }
        t->state = K_BLOCKED;
        return K_PENDING;
    }

    /* First call: the caller must own the lock. */
    if (l->owner != cur) return -K_EINVAL;

    q_push_back(&c->qhead, &c->qtail, cur);
    t->pending = PEND_COND;
    t->p_cond = cond;
    t->p_cond_lock = lock;
    t->cond_woken = 0;
    t->state = K_BLOCKED;

    l->owner = K_TID_NONE;
    lock_handoff(l);
    return K_PENDING;
}

int k_cond_signal(int cond) {
    int w;
    int lock;
    klock *l;
    kcond *c;

    if (!valid_cond(cond)) return 0;
    c = &g_conds[cond];

    w = q_pop_first(&c->qhead, &c->qtail);
    if (w == K_TID_NONE) return 0;

    lock = g_threads[w].p_cond_lock;
    if (!valid_lock(lock)) {
        /* The lock is gone; keep the waiter queued instead of losing it. */
        q_push_front(&c->qhead, &c->qtail, w);
        return 0;
    }
    l = &g_locks[lock];

    /* Longest waiter goes to the front of the lock's queue. */
    q_push_front(&l->qhead, &l->qtail, w);
    g_threads[w].cond_woken = 1;
    make_ready(w);

    if (l->owner == K_TID_NONE) lock_handoff(l);
    return 0;
}

int k_cond_broadcast(int cond) {
    int arr[K_MAX_THREADS];
    int n = 0;
    int i;
    kcond *c;

    if (!valid_cond(cond)) return 0;
    c = &g_conds[cond];

    while (n < K_MAX_THREADS) {
        int w = q_pop_first(&c->qhead, &c->qtail);
        if (w == K_TID_NONE) break;
        arr[n++] = w;
    }
    if (n == 0) return 0;

    /* Push in reverse so that the FIFO order is preserved at the front. */
    for (i = n - 1; i >= 0; i--) {
        int lock = g_threads[arr[i]].p_cond_lock;
        if (!valid_lock(lock)) continue;
        q_push_front(&g_locks[lock].qhead, &g_locks[lock].qtail, arr[i]);
    }
    for (i = 0; i < n; i++) {
        g_threads[arr[i]].cond_woken = 1;
        make_ready(arr[i]);
    }

    /* A lock that is free is handed straight to its front waiter. */
    for (i = 0; i < n; i++) {
        int lock = g_threads[arr[i]].p_cond_lock;
        if (!valid_lock(lock)) continue;
        if (g_locks[lock].owner == K_TID_NONE)
            lock_handoff(&g_locks[lock]);
    }
    return 0;
}

int k_cond_destroy(int cond) {
    if (!valid_cond(cond)) return -K_EINVAL;
    if (g_conds[cond].qhead != K_TID_NONE) return -K_EBUSY;

    g_conds[cond].used = 0;
    g_conds[cond].qhead = K_TID_NONE;
    g_conds[cond].qtail = K_TID_NONE;
    return 0;
}
