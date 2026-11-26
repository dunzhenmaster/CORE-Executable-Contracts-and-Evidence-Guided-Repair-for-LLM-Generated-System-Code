/*
 * Deterministic cooperative kernel (single-file implementation).
 *
 * Model: the caller drives execution with k_run(); one step invokes one READY
 * thread function once. All bookkeeping lives in fixed tables below.
 */

#include "kernel.h"

/* Pending blocking operation recorded per thread. */
enum {
    OP_NONE = 0,
    OP_ACQUIRE,
    OP_COND_WAIT,
    OP_JOIN
};

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    int op;
    int op_lock;
    int op_cond;
    int op_tid;
    int op_done;                    /* pending op satisfied -> retry returns 0 */
    int join_q[K_MAX_THREADS];      /* FIFO of threads blocked in k_join(this) */
    int join_len;
} k_thread_t;

typedef struct {
    int used;
    int owner;
    int q[K_MAX_THREADS];           /* FIFO waiters */
    int qlen;
} k_lock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];           /* FIFO waiters */
    int qlen;
} k_cond_t;

static k_thread_t g_threads[K_MAX_THREADS];
static k_lock_t g_locks[K_MAX_LOCKS];
static k_cond_t g_conds[K_MAX_CONDS];

static unsigned long g_ready_seq[K_MAX_THREADS];
static unsigned long g_ready_ctr;

static int g_cur = K_TID_NONE;
static int g_requeued = 0;

/* ---------------------------------------------------------------- helpers */

static int in_step(void) { return g_cur != K_TID_NONE; }

static int tid_ok(int tid) { return tid >= 0 && tid < K_MAX_THREADS; }

static int lock_ok(int h) { return h >= 0 && h < K_MAX_LOCKS && g_locks[h].used; }

static int cond_ok(int h) { return h >= 0 && h < K_MAX_CONDS && g_conds[h].used; }

static void thread_clear_op(int tid) {
    k_thread_t *t = &g_threads[tid];
    t->op = OP_NONE;
    t->op_lock = K_TID_NONE;
    t->op_cond = K_TID_NONE;
    t->op_tid = K_TID_NONE;
    t->op_done = 0;
}

/* Mark a thread READY at the back of the ready order. */
static void thread_make_ready(int tid) {
    g_threads[tid].state = K_READY;
    g_ready_seq[tid] = ++g_ready_ctr;
}

static int pick_ready(void) {
    int best = K_TID_NONE;
    unsigned long best_seq = 0;
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state != K_READY) continue;
        if (best == K_TID_NONE
            || g_ready_seq[i] < best_seq
            || (g_ready_seq[i] == best_seq && i < best)) {
            best = i;
            best_seq = g_ready_seq[i];
        }
    }
    return best;
}

/* Generic FIFO queue helpers over a fixed int array. */
static int q_contains(const int *q, int len, int tid) {
    int i;
    for (i = 0; i < len; i++) {
        if (q[i] == tid) return 1;
    }
    return 0;
}

static void q_push_back(int *q, int *len, int tid) {
    if (*len >= K_MAX_THREADS) return;
    q[(*len)++] = tid;
}

static void q_push_front(int *q, int *len, int tid) {
    int i;
    if (*len >= K_MAX_THREADS) return;
    for (i = *len; i > 0; i--) q[i] = q[i - 1];
    q[0] = tid;
    (*len)++;
}

static int q_pop_front(int *q, int *len) {
    int v = q[0];
    int i;
    for (i = 1; i < *len; i++) q[i - 1] = q[i];
    (*len)--;
    return v;
}

static void q_prepend(int *q, int *len, const int *vals, int n) {
    int tmp[K_MAX_THREADS];
    int k = 0;
    int i;

    for (i = 0; i < n && k < K_MAX_THREADS; i++) tmp[k++] = vals[i];
    for (i = 0; i < *len && k < K_MAX_THREADS; i++) tmp[k++] = q[i];
    for (i = 0; i < k; i++) q[i] = tmp[i];
    *len = k;
}

/* Release the lock held by the caller: hand ownership straight to the head of
 * the waiter queue (never letting a merely-READY thread overtake), else free. */
static void lock_yield_to_head(k_lock_t *l) {
    if (l->qlen > 0) {
        int h = q_pop_front(l->q, &l->qlen);
        l->owner = h;
        thread_make_ready(h);
    } else {
        l->owner = K_TID_NONE;
    }
}

/* Move a condition waiter to its lock: takes ownership at once if it is free,
 * otherwise joins the front of the lock's waiter queue and STAYS BLOCKED until
 * the ownership is handed over to it (contract 6.10). */
static void cond_waiter_to_lock(int w) {
    k_thread_t *t = &g_threads[w];
    k_lock_t *l = &g_locks[t->op_lock];

    if (l->owner == K_TID_NONE) {
        l->owner = w;
        thread_make_ready(w);
    } else {
        q_push_front(l->q, &l->qlen, w);
    }
}

/* --------------------------------------------------------------- threads */

void k_init(void) {
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_threads[i].state = K_UNUSED;
        g_threads[i].join_len = 0;
        thread_clear_op(i);
        g_ready_seq[i] = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].qlen = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].qlen = 0;
    }
    g_ready_ctr = 0;
    g_cur = K_TID_NONE;
    g_requeued = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int i;

    if (fn == NULL) return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_UNUSED || g_threads[i].state == K_EXITED) {
            g_threads[i].fn = fn;
            g_threads[i].arg = arg;
            g_threads[i].join_len = 0;
            thread_clear_op(i);
            thread_make_ready(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (!tid_ok(tid)) return K_UNUSED;
    return g_threads[tid].state;
}

int k_current(void) { return g_cur; }

int k_run(int max_steps) {
    int steps = 0;

    if (max_steps < 0) return -1;
    while (steps < max_steps) {
        int t = pick_ready();
        if (t == K_TID_NONE) break;
        g_cur = t;
        g_requeued = 0;
        steps++;
        if (g_threads[t].fn != NULL) g_threads[t].fn(g_threads[t].arg);
        if (g_threads[t].state == K_READY && !g_requeued) {
            g_ready_seq[t] = ++g_ready_ctr;
        }
        g_cur = K_TID_NONE;
        g_requeued = 0;
    }
    return steps;
}

void k_yield(void) {
    if (!in_step()) return;
    if (g_threads[g_cur].state != K_READY) return;
    g_ready_seq[g_cur] = ++g_ready_ctr;
    g_requeued = 1;
}

void k_exit(void) {
    int t, n, i;
    int joiners[K_MAX_THREADS];

    if (!in_step()) return;
    t = g_cur;
    if (g_threads[t].state == K_EXITED) return;

    g_threads[t].state = K_EXITED;
    thread_clear_op(t);

    /* Wake every thread blocked in k_join(t), in join order. */
    n = g_threads[t].join_len;
    for (i = 0; i < n; i++) joiners[i] = g_threads[t].join_q[i];
    g_threads[t].join_len = 0;
    for (i = 0; i < n; i++) {
        int j = joiners[i];
        if (j == t || !tid_ok(j)) continue;
        if (g_threads[j].state != K_BLOCKED) continue;
        g_threads[j].op_done = 1;
        thread_make_ready(j);
    }
}

int k_join(int tid) {
    k_thread_t *me;
    k_thread_t *tgt;

    if (!in_step()) return -K_EINVAL;
    if (!tid_ok(tid)) return -K_EINVAL;
    me = &g_threads[g_cur];
    if (tid == g_cur) return -K_EINVAL;
    if (g_threads[tid].state == K_UNUSED) return -K_EINVAL;

    /* Retry of a join that was satisfied while blocked. */
    if (me->op == OP_JOIN && me->op_tid == tid && me->op_done) {
        thread_clear_op(g_cur);
        return 0;
    }
    if (g_threads[tid].state == K_EXITED) return 0;

    tgt = &g_threads[tid];
    if (!q_contains(tgt->join_q, tgt->join_len, g_cur)) {
        q_push_back(tgt->join_q, &tgt->join_len, g_cur);
    }
    me->op = OP_JOIN;
    me->op_lock = K_TID_NONE;
    me->op_cond = K_TID_NONE;
    me->op_tid = tid;
    me->op_done = 0;
    me->state = K_BLOCKED;
    return K_PENDING;
}

/* ----------------------------------------------------------------- locks */

int k_lock_create(void) {
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    k_lock_t *l;
    k_thread_t *t;
    int me;

    if (!in_step()) return -K_EINVAL;
    if (!lock_ok(lock)) return -K_EINVAL;

    me = g_cur;
    l = &g_locks[lock];
    t = &g_threads[me];

    /* Retry of a pending acquire: ownership is handed over, not re-queued. */
    if (t->op == OP_ACQUIRE && t->op_lock == lock) {
        if (l->owner == me) {
            thread_clear_op(me);
            return 0;
        }
        t->state = K_BLOCKED;
        return K_PENDING;
    }

    /* The owner re-acquiring keeps ownership; it is never queued (inv. 7). */
    if (l->owner == me) return 0;

    if (l->owner == K_TID_NONE) {
        l->owner = me;
        return 0;
    }

    if (!q_contains(l->q, l->qlen, me)) q_push_back(l->q, &l->qlen, me);
    t->op = OP_ACQUIRE;
    t->op_lock = lock;
    t->op_cond = K_TID_NONE;
    t->op_tid = K_TID_NONE;
    t->op_done = 0;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    k_lock_t *l;

    if (!in_step()) return -K_EINVAL;
    if (!lock_ok(lock)) return -K_EINVAL;

    l = &g_locks[lock];
    if (l->owner != g_cur) return -K_EPERM;

    lock_yield_to_head(l);
    return 0;
}

int k_lock_destroy(int lock) {
    k_lock_t *l;

    /* Destroying a lock is allowed outside a step (contract 14). */
    if (!lock_ok(lock)) return -K_EINVAL;

    l = &g_locks[lock];
    if (l->owner != K_TID_NONE || l->qlen > 0) return -K_EBUSY;

    l->used = 0;
    l->owner = K_TID_NONE;
    l->qlen = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_ok(lock)) return K_TID_NONE;
    return g_locks[lock].owner;
}

/* --------------------------------------------------- condition variables */

int k_cond_create(void) {
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    k_cond_t *c;
    k_lock_t *l;
    k_thread_t *t;
    int me;

    if (!in_step()) return -K_EINVAL;
    if (!cond_ok(cond)) return -K_EINVAL;
    if (!lock_ok(lock)) return -K_EINVAL;

    me = g_cur;
    c = &g_conds[cond];
    l = &g_locks[lock];
    t = &g_threads[me];

    /* Retry of a wait that was signalled: completes once the lock is owned. */
    if (t->op == OP_COND_WAIT && t->op_cond == cond && t->op_lock == lock) {
        if (l->owner == me) {
            thread_clear_op(me);
            return 0;
        }
        /* Signalled but the lock is still held by somebody else: stay queued. */
        t->state = K_BLOCKED;
        return K_PENDING;
    }

    if (l->owner != me) return -K_EINVAL;

    if (!q_contains(c->q, c->qlen, me)) q_push_back(c->q, &c->qlen, me);
    t->op = OP_COND_WAIT;
    t->op_lock = lock;
    t->op_cond = cond;
    t->op_tid = K_TID_NONE;
    t->op_done = 0;
    t->state = K_BLOCKED;

    /* Release the lock (rule 5.3 hand-off applies). */
    lock_yield_to_head(l);
    return K_PENDING;
}

int k_cond_signal(int cond) {
    k_cond_t *c;
    int w;

    /* Signalling is allowed outside a step (contract 14). */
    if (!cond_ok(cond)) return -K_EINVAL;

    c = &g_conds[cond];
    if (c->qlen == 0) return 0;     /* no waiter: nothing is remembered */

    w = q_pop_front(c->q, &c->qlen);
    cond_waiter_to_lock(w);
    return 0;
}

int k_cond_broadcast(int cond) {
    k_cond_t *c;
    int batch[K_MAX_THREADS];
    int group[K_MAX_THREADS];
    int owns[K_MAX_THREADS];
    int n, i, lk;

    /* Broadcasting is allowed outside a step (contract 14). */
    if (!cond_ok(cond)) return -K_EINVAL;

    c = &g_conds[cond];
    n = c->qlen;
    if (n == 0) return 0;

    /* Detach the whole FIFO batch from the condition. */
    for (i = 0; i < n; i++) {
        batch[i] = c->q[i];
        owns[i] = 0;
    }
    c->qlen = 0;

    /* The longest-waiting waiter of each free lock takes ownership at once. */
    for (i = 0; i < n; i++) {
        k_lock_t *l = &g_locks[g_threads[batch[i]].op_lock];
        if (l->owner == K_TID_NONE) {
            l->owner = batch[i];
            owns[i] = 1;
        }
    }

    /* The rest join the front of their lock's queue, relative order kept, and
     * remain K_BLOCKED until the lock is handed over to them (contract 6.11). */
    for (lk = 0; lk < K_MAX_LOCKS; lk++) {
        int g = 0;
        for (i = 0; i < n; i++) {
            if (owns[i]) continue;
            if (g_threads[batch[i]].op_lock != lk) continue;
            group[g++] = batch[i];
        }
        if (g > 0) q_prepend(g_locks[lk].q, &g_locks[lk].qlen, group, g);
    }

    /* Only waiters that already own their lock become READY. */
    for (i = 0; i < n; i++) {
        if (owns[i]) thread_make_ready(batch[i]);
    }
    return 0;
}

int k_cond_destroy(int cond) {
    k_cond_t *c;

    /* Destroying a condition variable is allowed outside a step (contract 14). */
    if (!cond_ok(cond)) return -K_EINVAL;

    c = &g_conds[cond];
    if (c->qlen > 0) return -K_EBUSY;

    c->used = 0;
    c->qlen = 0;
    return 0;
}
