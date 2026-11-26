#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 * All bookkeeping lives in fixed tables; no allocator, threads or signals.
 */

#define K_QCAP (2 * K_MAX_THREADS)

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;         /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    int in_ready;      /* member of the READY queue */
    int running;       /* inside its step function */
    int waiting_lock;  /* lock handle while queued on it, else K_HANDLE_NONE */
    int cond;          /* cond handle while a cond wait is pending, else K_HANDLE_NONE */
    int cond_lock;     /* lock released by the pending cond wait */
    int join_target;   /* tid being joined, else K_TID_NONE */
} k_thread_t;

typedef struct {
    int used;
    int owner;               /* tid or K_TID_NONE */
    int q[K_MAX_THREADS];    /* FIFO wait queue */
    int qn;
} k_lock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];    /* FIFO wait queue */
    int qn;
} k_cond_t;

static k_thread_t thr[K_MAX_THREADS];
static k_lock_t lk[K_MAX_LOCKS];
static k_cond_t cd[K_MAX_CONDS];
static int join_q[K_MAX_THREADS][K_MAX_THREADS];
static int join_qn[K_MAX_THREADS];

static int ready_q[K_QCAP];
static int rq_head;
static int rq_n;
static int cur;   /* tid inside a step, K_TID_NONE outside */

static void rq_push(int t) {
    int tail = (rq_head + rq_n) % K_QCAP;
    ready_q[tail] = t;
    rq_n++;
    thr[t].in_ready = 1;
}

/* Pop the front of the READY queue (longest-READY thread; FIFO order
 * already encodes the tie-break by arrival). */
static int rq_pop(void) {
    int t = ready_q[rq_head];
    rq_head = (rq_head + 1) % K_QCAP;
    rq_n--;
    thr[t].in_ready = 0;
    return t;
}

/* Hand the lock to its longest-waiting queued thread, if any; else free it. */
static void lock_handoff(int lock) {
    k_lock_t *L = &lk[lock];
    int i;
    if (L->qn > 0) {
        int w = L->q[0];
        for (i = 1; i < L->qn; i++) L->q[i - 1] = L->q[i];
        L->qn--;
        L->owner = w;
        thr[w].waiting_lock = K_HANDLE_NONE;
        thr[w].state = K_READY;
        rq_push(w);
    } else {
        L->owner = K_TID_NONE;
    }
}

void k_init(void) {
    int i, j;
    for (i = 0; i < K_MAX_THREADS; i++) {
        thr[i].fn = (k_thread_fn)0;
        thr[i].arg = (void *)0;
        thr[i].state = K_UNUSED;
        thr[i].in_ready = 0;
        thr[i].running = 0;
        thr[i].waiting_lock = K_HANDLE_NONE;
        thr[i].cond = K_HANDLE_NONE;
        thr[i].cond_lock = K_HANDLE_NONE;
        thr[i].join_target = K_TID_NONE;
        join_qn[i] = 0;
        for (j = 0; j < K_MAX_THREADS; j++) join_q[i][j] = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        lk[i].used = 0;
        lk[i].owner = K_TID_NONE;
        lk[i].qn = 0;
        for (j = 0; j < K_MAX_THREADS; j++) lk[i].q[j] = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        cd[i].used = 0;
        cd[i].qn = 0;
        for (j = 0; j < K_MAX_THREADS; j++) cd[i].q[j] = 0;
    }
    rq_head = 0;
    rq_n = 0;
    cur = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int t;
    if (fn == (k_thread_fn)0) return K_TID_NONE;
    for (t = 0; t < K_MAX_THREADS; t++) {
        if (thr[t].state == K_UNUSED) {
            thr[t].fn = fn;
            thr[t].arg = arg;
            thr[t].state = K_READY;
            thr[t].in_ready = 0;
            thr[t].running = 0;
            thr[t].waiting_lock = K_HANDLE_NONE;
            thr[t].cond = K_HANDLE_NONE;
            thr[t].cond_lock = K_HANDLE_NONE;
            thr[t].join_target = K_TID_NONE;
            rq_push(t);
            return t;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return thr[tid].state;
}

int k_current(void) {
    return cur;
}

int k_run(int max_steps) {
    int steps = 0;
    if (max_steps < 0) return -1;
    while (steps < max_steps && rq_n > 0) {
        int t = rq_pop();
        cur = t;
        thr[t].running = 1;
        thr[t].fn(thr[t].arg);
        thr[t].running = 0;
        cur = K_TID_NONE;
        if (thr[t].state == K_READY && !thr[t].in_ready) rq_push(t);
        steps++;
    }
    return steps;
}

void k_yield(void) {
    int t;
    if (cur < 0) return;
    t = cur;
    if (!thr[t].running) return;
    thr[t].running = 0;
    if (thr[t].state == K_READY && !thr[t].in_ready) rq_push(t);
}

void k_exit(void) {
    int t, i;
    if (cur < 0) return;
    t = cur;
    thr[t].state = K_EXITED;
    thr[t].running = 0;
    /* Wake every thread blocked in k_join(t), in join order. */
    for (i = 0; i < join_qn[t]; i++) {
        int w = join_q[t][i];
        thr[w].join_target = K_TID_NONE;
        if (thr[w].state == K_BLOCKED) {
            thr[w].state = K_READY;
            rq_push(w);
        }
    }
    join_qn[t] = 0;
}

int k_join(int tid) {
    if (cur < 0) return -K_EINVAL;                       /* step context required */
    if (tid < 0 || tid >= K_MAX_THREADS) return -K_EINVAL;
    if (tid == cur) return -K_EINVAL;
    if (thr[tid].state == K_UNUSED) return -K_EINVAL;
    if (thr[tid].state == K_EXITED) return 0;
    thr[cur].join_target = tid;
    join_q[tid][join_qn[tid]++] = cur;
    thr[cur].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void) {
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!lk[i].used) {
            lk[i].used = 1;
            lk[i].owner = K_TID_NONE;
            lk[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    k_lock_t *L;
    if (cur < 0) return -K_EINVAL;                       /* step context required */
    if (lock < 0 || lock >= K_MAX_LOCKS || !lk[lock].used) return -K_EINVAL;
    L = &lk[lock];
    if (L->owner == cur) return 0;                       /* retry after handoff */
    if (L->owner != K_TID_NONE) {
        int t = cur;
        if (thr[t].waiting_lock != lock) {               /* never enqueue twice */
            L->q[L->qn++] = t;
            thr[t].waiting_lock = lock;
        }
        thr[t].state = K_BLOCKED;
        return K_PENDING;
    }
    L->owner = cur;
    return 0;
}

int k_lock_release(int lock) {
    if (cur < 0) return -K_EINVAL;                       /* step context required */
    if (lock < 0 || lock >= K_MAX_LOCKS || !lk[lock].used) return -K_EINVAL;
    if (lk[lock].owner != cur) return -K_EPERM;
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !lk[lock].used) return -K_EINVAL;
    if (lk[lock].owner != K_TID_NONE || lk[lock].qn > 0) return -K_EBUSY;
    lk[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !lk[lock].used) return K_TID_NONE;
    return lk[lock].owner;
}

int k_cond_create(void) {
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!cd[i].used) {
            cd[i].used = 1;
            cd[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    int t;
    if (cur < 0) return -K_EINVAL;                       /* step context required */
    if (cond < 0 || cond >= K_MAX_CONDS || !cd[cond].used) return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !lk[lock].used) return -K_EINVAL;
    t = cur;
    if (lk[lock].owner != t) return -K_EINVAL;           /* must hold the lock */
    if (thr[t].cond != K_HANDLE_NONE) {
        /* Retry after being woken: the lock is ours again, wait completed. */
        thr[t].cond = K_HANDLE_NONE;
        thr[t].cond_lock = K_HANDLE_NONE;
        return 0;
    }
    cd[cond].q[cd[cond].qn++] = t;
    thr[t].cond = cond;
    thr[t].cond_lock = lock;
    lk[lock].owner = K_TID_NONE;
    lock_handoff(lock);                                  /* pass to lock queue head */
    thr[t].state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond) {
    int w, lock, i;
    k_lock_t *L;
    if (cond < 0 || cond >= K_MAX_CONDS || !cd[cond].used) return -K_EINVAL;
    if (cd[cond].qn == 0) return 0;                      /* not remembered */
    w = cd[cond].q[0];
    for (i = 1; i < cd[cond].qn; i++) cd[cond].q[i - 1] = cd[cond].q[i];
    cd[cond].qn--;
    lock = thr[w].cond_lock;
    L = &lk[lock];
    for (i = L->qn; i > 0; i--) L->q[i] = L->q[i - 1];
    L->q[0] = w;                                         /* front: cannot be overtaken */
    L->qn++;
    thr[w].waiting_lock = lock;
    if (L->owner == K_TID_NONE) lock_handoff(lock);      /* free: takes it now */
    return 0;
}

int k_cond_broadcast(int cond) {
    int wq[K_MAX_THREADS];
    int wn, i, w, lock;
    if (cond < 0 || cond >= K_MAX_CONDS || !cd[cond].used) return -K_EINVAL;
    wn = cd[cond].qn;
    if (wn == 0) return 0;
    for (i = 0; i < wn; i++) wq[i] = cd[cond].q[i];
    cd[cond].qn = 0;
    /* Move every waiter to the front of its own lock queue, preserving
     * relative FIFO order (walk backwards so front inserts stay in order). */
    for (i = wn - 1; i >= 0; i--) {
        k_lock_t *L;
        int j;
        w = wq[i];
        lock = thr[w].cond_lock;
        L = &lk[lock];
        for (j = L->qn; j > 0; j--) L->q[j] = L->q[j - 1];
        L->q[0] = w;
        L->qn++;
        thr[w].waiting_lock = lock;
    }
    /* Only the head of each queue may take a free lock; no barging. */
    for (i = 0; i < wn; i++) {
        w = wq[i];
        lock = thr[w].cond_lock;
        if (lk[lock].owner == K_TID_NONE) lock_handoff(lock);
    }
    return 0;
}

int k_cond_destroy(int cond) {
    if (cond < 0 || cond >= K_MAX_CONDS || !cd[cond].used) return -K_EINVAL;
    if (cd[cond].qn > 0) return -K_EBUSY;
    cd[cond].used = 0;
    return 0;
}
