#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in fixed static tables; no allocation, no threads,
 * no signals, no atomics.
 *
 * READY ordering is implemented with a monotonically increasing clock: every
 * time a thread enters the READY queue it stamps an ever larger sequence
 * number, so "longest READY first (FIFO), ties by lower tid" is simply
 * "smallest sequence wins".
 */

#define WK_NONE 0
#define WK_LOCK 1 /* blocked on a lock, queued in that lock's FIFO queue */
#define WK_COND 2 /* blocked on a condition variable                     */
#define WK_JOIN 3 /* blocked joining another thread                      */

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
} k_thread;

static k_thread g_threads[K_MAX_THREADS];
static unsigned long g_ready_seq[K_MAX_THREADS];

static int g_wait_kind[K_MAX_THREADS];
static int g_wait_obj[K_MAX_THREADS];  /* lock handle, cond handle or join tid */
static int g_wait_lock[K_MAX_THREADS]; /* for WK_COND: lock to reacquire       */
static unsigned long g_join_seq[K_MAX_THREADS];

static int g_lock_used[K_MAX_LOCKS];
static int g_lock_owner[K_MAX_LOCKS];
static int g_lock_q[K_MAX_LOCKS][K_MAX_THREADS];
static int g_lock_n[K_MAX_LOCKS];

static int g_cond_used[K_MAX_CONDS];
static int g_cond_q[K_MAX_CONDS][K_MAX_THREADS];
static int g_cond_n[K_MAX_CONDS];

static int g_current = K_TID_NONE;
static int g_in_step = 0;
static unsigned long g_clock = 0;

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static int lock_valid(int l) {
    return l >= 0 && l < K_MAX_LOCKS && g_lock_used[l];
}

static int cond_valid(int c) {
    return c >= 0 && c < K_MAX_CONDS && g_cond_used[c];
}

static unsigned long tick(void) {
    g_clock++;
    return g_clock;
}

static void make_ready(int tid) {
    g_threads[tid].state = K_READY;
    g_ready_seq[tid] = tick();
}

static void clear_wait(int tid) {
    g_wait_kind[tid] = WK_NONE;
    g_wait_obj[tid] = K_TID_NONE;
    g_wait_lock[tid] = K_HANDLE_NONE;
}

static void lock_push_back(int l, int tid) {
    g_lock_q[l][g_lock_n[l]++] = tid;
}

static void lock_push_front(int l, int tid) {
    int i;
    for (i = g_lock_n[l]; i > 0; i--) {
        g_lock_q[l][i] = g_lock_q[l][i - 1];
    }
    g_lock_q[l][0] = tid;
    g_lock_n[l]++;
}

static int lock_pop_front(int l) {
    int tid = g_lock_q[l][0];
    int i;
    for (i = 1; i < g_lock_n[l]; i++) {
        g_lock_q[l][i - 1] = g_lock_q[l][i];
    }
    g_lock_n[l]--;
    return tid;
}

static int cond_pop_front(int c) {
    int tid = g_cond_q[c][0];
    int i;
    for (i = 1; i < g_cond_n[c]; i++) {
        g_cond_q[c][i - 1] = g_cond_q[c][i];
    }
    g_cond_n[c]--;
    return tid;
}

static int pick_ready(void) {
    int best = K_TID_NONE;
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state != K_READY) {
            continue;
        }
        if (best == K_TID_NONE || g_ready_seq[i] < g_ready_seq[best]) {
            best = i;
        }
    }
    return best;
}

/* Hand the lock to the longest-waiting queued thread (no barging), or make it
 * free when nobody waits. Used by release and by cond_wait's implicit release. */
static void lock_pass_on(int l) {
    if (g_lock_n[l] > 0) {
        int t = lock_pop_front(l);
        g_lock_owner[l] = t;
        if (g_wait_kind[t] == WK_LOCK) {
            clear_wait(t);
        }
        make_ready(t);
    } else {
        g_lock_owner[l] = K_TID_NONE;
    }
}

/* ------------------------------------------------------------------ */
/* lifecycle                                                           */
/* ------------------------------------------------------------------ */

void k_init(void) {
    int i, j;

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].state = K_UNUSED;
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_ready_seq[i] = 0;
        clear_wait(i);
        g_join_seq[i] = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_lock_used[i] = 0;
        g_lock_owner[i] = K_TID_NONE;
        g_lock_n[i] = 0;
        for (j = 0; j < K_MAX_THREADS; j++) {
            g_lock_q[i][j] = K_TID_NONE;
        }
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_cond_used[i] = 0;
        g_cond_n[i] = 0;
        for (j = 0; j < K_MAX_THREADS; j++) {
            g_cond_q[i][j] = K_TID_NONE;
        }
    }
    g_current = K_TID_NONE;
    g_in_step = 0;
    g_clock = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int i;

    if (fn == NULL) {
        return K_TID_NONE;
    }
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_UNUSED || g_threads[i].state == K_EXITED) {
            g_threads[i].fn = fn;
            g_threads[i].arg = arg;
            clear_wait(i);
            g_join_seq[i] = 0;
            make_ready(i);
            return i;
        }
    }
    return K_TID_NONE;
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

    if (max_steps < 0) {
        return -1;
    }
    while (steps < max_steps) {
        int t = pick_ready();
        k_thread_fn fn;

        if (t == K_TID_NONE) {
            break;
        }
        g_current = t;
        g_in_step = 1;
        fn = g_threads[t].fn;
        fn(g_threads[t].arg);
        g_in_step = 0;
        g_current = K_TID_NONE;
        if (g_threads[t].state == K_READY) {
            g_ready_seq[t] = tick(); /* back of the READY queue */
        }
        steps++;
    }
    return steps;
}

void k_yield(void) {
    if (!g_in_step || g_current == K_TID_NONE) {
        return;
    }
    if (g_threads[g_current].state == K_READY) {
        g_ready_seq[g_current] = tick();
    }
}

void k_exit(void) {
    int t;
    int waiters = 0;
    int i;

    if (!g_in_step || g_current == K_TID_NONE) {
        return;
    }
    t = g_current;
    g_threads[t].state = K_EXITED;
    clear_wait(t);

    /* wake every thread blocked joining t, in the order they entered the join */
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (i != t && g_threads[i].state == K_BLOCKED &&
            g_wait_kind[i] == WK_JOIN && g_wait_obj[i] == t) {
            waiters++;
        }
    }
    while (waiters-- > 0) {
        int best = K_TID_NONE;

        for (i = 0; i < K_MAX_THREADS; i++) {
            if (g_threads[i].state == K_BLOCKED && g_wait_kind[i] == WK_JOIN &&
                g_wait_obj[i] == t) {
                if (best == K_TID_NONE || g_join_seq[i] < g_join_seq[best]) {
                    best = i;
                }
            }
        }
        if (best == K_TID_NONE) {
            break;
        }
        clear_wait(best);
        make_ready(best);
    }
}

int k_join(int tid) {
    int cur;

    if (!g_in_step || g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (tid < 0 || tid >= K_MAX_THREADS) {
        return -K_EINVAL;
    }
    cur = g_current;
    if (tid == cur) {
        return -K_EINVAL;
    }
    if (g_threads[tid].state == K_EXITED) {
        return 0;
    }
    if (g_threads[tid].state == K_UNUSED) {
        return -K_EINVAL;
    }
    if (!(g_wait_kind[cur] == WK_JOIN && g_wait_obj[cur] == tid)) {
        g_wait_kind[cur] = WK_JOIN;
        g_wait_obj[cur] = tid;
        g_join_seq[cur] = tick();
    }
    g_threads[cur].state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void) {
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_lock_used[i]) {
            g_lock_used[i] = 1;
            g_lock_owner[i] = K_TID_NONE;
            g_lock_n[i] = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    int cur;

    if (!g_in_step || g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    cur = g_current;
    /* A lock with queued waiters must go to the head of the queue, never to a
     * thread that merely happened to be READY (no barging, contract 5.4). */
    if (g_lock_owner[lock] == K_TID_NONE && g_lock_n[lock] > 0) {
        int t = lock_pop_front(lock);

        g_lock_owner[lock] = t;
        if (g_wait_kind[t] == WK_LOCK) {
            clear_wait(t);
        }
        make_ready(t);
    }
    if (g_lock_owner[lock] == cur) {
        /* already the owner: keep the "owner is never queued" invariant */
        if (g_wait_kind[cur] == WK_LOCK && g_wait_obj[cur] == lock) {
            clear_wait(cur);
        }
        return 0;
    }
    if (g_lock_owner[lock] == K_TID_NONE) {
        g_lock_owner[lock] = cur;
        if (g_wait_kind[cur] == WK_LOCK && g_wait_obj[cur] == lock) {
            clear_wait(cur);
        }
        return 0;
    }
    /* held by someone else: queue once, then block */
    if (!(g_wait_kind[cur] == WK_LOCK && g_wait_obj[cur] == lock)) {
        lock_push_back(lock, cur);
        g_wait_kind[cur] = WK_LOCK;
        g_wait_obj[cur] = lock;
    }
    g_threads[cur].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (!g_in_step || g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (g_lock_owner[lock] != g_current) {
        return -K_EPERM;
    }
    lock_pass_on(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    /* destroy is allowed outside a step (contract 14); it only needs a valid
     * handle and an idle, waiter-free lock. */
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (g_lock_owner[lock] != K_TID_NONE || g_lock_n[lock] != 0) {
        return -K_EBUSY;
    }
    g_lock_used[lock] = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_valid(lock)) {
        return K_TID_NONE;
    }
    return g_lock_owner[lock];
}

/* ------------------------------------------------------------------ */
/* condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void) {
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_cond_used[i]) {
            g_cond_used[i] = 1;
            g_cond_n[i] = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    int cur;

    if (!g_in_step || g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (!cond_valid(cond) || !lock_valid(lock)) {
        return -K_EINVAL;
    }
    cur = g_current;

    if (g_wait_kind[cur] == WK_COND && g_wait_obj[cur] == cond) {
        if (g_lock_owner[lock] == cur) {
            /* signalled and the lock is owned again: done */
            clear_wait(cur);
            return 0;
        }
        /* signalled but still queued for the lock: block again */
        g_threads[cur].state = K_BLOCKED;
        return K_PENDING;
    }

    if (g_lock_owner[lock] != cur) {
        return -K_EINVAL; /* must hold the lock */
    }

    /* first wait: enqueue on the condition, release the lock, block */
    g_cond_q[cond][g_cond_n[cond]++] = cur;
    g_wait_kind[cur] = WK_COND;
    g_wait_obj[cur] = cond;
    g_wait_lock[cur] = lock;
    g_threads[cur].state = K_BLOCKED;
    lock_pass_on(lock);
    return K_PENDING;
}

int k_cond_signal(int cond) {
    int w;
    int lk;

    /* signal may be called outside a step (contract 14) */
    if (!cond_valid(cond)) {
        return -K_EINVAL;
    }
    if (g_cond_n[cond] == 0) {
        return 0; /* nothing remembered */
    }
    w = cond_pop_front(cond);
    lk = g_wait_lock[w];
    if (!lock_valid(lk)) {
        clear_wait(w);
        make_ready(w);
        return 0;
    }
    /* move the longest waiter to the front of the lock's FIFO queue; it stays
     * BLOCKED and does not become runnable until it owns the lock (6.10). */
    lock_push_front(lk, w);
    g_threads[w].state = K_BLOCKED;
    if (g_lock_owner[lk] == K_TID_NONE) {
        /* the lock is free: its queue head (the waiter just woken) takes it */
        int g = lock_pop_front(lk);

        g_lock_owner[lk] = g;
        if (g_wait_kind[g] == WK_LOCK) {
            clear_wait(g);
        }
        make_ready(g);
    }
    return 0;
}

int k_cond_broadcast(int cond) {
    int wlist[K_MAX_THREADS];
    int n = 0;
    int i;

    /* broadcast may be called outside a step (contract 14) */
    if (!cond_valid(cond)) {
        return -K_EINVAL;
    }
    if (g_cond_n[cond] == 0) {
        return 0;
    }
    while (g_cond_n[cond] > 0) {
        wlist[n++] = cond_pop_front(cond);
    }
    /* push in reverse so each lock queue keeps the waiters' FIFO order */
    for (i = n - 1; i >= 0; i--) {
        int lk = g_wait_lock[wlist[i]];
        if (lock_valid(lk)) {
            lock_push_front(lk, wlist[i]);
            g_threads[wlist[i]].state = K_BLOCKED;
        } else {
            clear_wait(wlist[i]);
            make_ready(wlist[i]);
        }
    }
    /* a free lock is taken only by its queue head; every other waiter stays
     * BLOCKED until the lock is released to it (6.11). */
    for (i = 0; i < n; i++) {
        int lk = g_wait_lock[wlist[i]];
        if (lock_valid(lk) && g_lock_owner[lk] == K_TID_NONE) {
            int g = lock_pop_front(lk);

            g_lock_owner[lk] = g;
            if (g_wait_kind[g] == WK_LOCK) {
                clear_wait(g);
            }
            make_ready(g);
        }
    }
    return 0;
}

int k_cond_destroy(int cond) {
    /* destroy is allowed outside a step (contract 14) */
    if (!cond_valid(cond)) {
        return -K_EINVAL;
    }
    if (g_cond_n[cond] != 0) {
        return -K_EBUSY;
    }
    g_cond_used[cond] = 0;
    return 0;
}
