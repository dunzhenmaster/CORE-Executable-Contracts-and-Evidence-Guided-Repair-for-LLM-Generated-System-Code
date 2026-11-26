#include "kernel.h"

#include <stddef.h>

/* Internal wait reasons. */
#define W_NONE 0
#define W_LOCK 1
#define W_COND 2
#define W_JOIN 3

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;                 /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    unsigned long long seq;    /* age in the READY queue (smaller = older)  */
    int reseq;                 /* requeued during the current step (yield)  */
    int wait_kind;
    int wait_obj;              /* lock/cond handle or join target tid       */
    int wait_lock;             /* lock associated with a cond wait          */
    int cond_pending;          /* outstanding cond wait, or K_HANDLE_NONE   */
    int cond_lock;             /* lock associated with cond_pending         */
    int woken;                 /* blocking call has completed / was released */
    int join_q[K_MAX_THREADS]; /* threads blocked in k_join(this thread)    */
    int join_len;
} kthread_t;

typedef struct {
    int used;
    int owner;
    int q[K_MAX_THREADS];
    int qlen;
} klock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];
    int qlen;
} kcond_t;

static kthread_t g_threads[K_MAX_THREADS];
static klock_t g_locks[K_MAX_LOCKS];
static kcond_t g_conds[K_MAX_CONDS];

static unsigned long long g_seq;
static int g_current = K_TID_NONE;
static int g_in_step;

/* ------------------------------------------------------------------ */
/* small FIFO helpers                                                  */
/* ------------------------------------------------------------------ */

static int q_contains(const int *q, int len, int tid) {
    int i;
    for (i = 0; i < len; i++) {
        if (q[i] == tid) return 1;
    }
    return 0;
}

static void q_push_back(int *q, int *len, int tid) {
    if (*len >= K_MAX_THREADS) return;
    if (q_contains(q, *len, tid)) return;
    q[*len] = tid;
    (*len)++;
}

static int q_pop_front(int *q, int *len) {
    int tid, i;
    if (*len <= 0) return K_TID_NONE;
    tid = q[0];
    for (i = 1; i < *len; i++) q[i - 1] = q[i];
    (*len)--;
    return tid;
}

static void q_remove(int *q, int *len, int tid) {
    int i, j;
    for (i = 0; i < *len; i++) {
        if (q[i] == tid) {
            for (j = i + 1; j < *len; j++) q[j - 1] = q[j];
            (*len)--;
            return;
        }
    }
}

static void q_insert(int *q, int *len, int pos, int tid) {
    int i;
    if (*len >= K_MAX_THREADS) return;
    if (pos < 0) pos = 0;
    if (pos > *len) pos = *len;
    for (i = *len; i > pos; i--) q[i] = q[i - 1];
    q[pos] = tid;
    (*len)++;
}

/* ------------------------------------------------------------------ */
/* state helpers                                                       */
/* ------------------------------------------------------------------ */

static int in_step_ctx(void) {
    return g_in_step && g_current >= 0 && g_current < K_MAX_THREADS &&
           g_threads[g_current].state != K_EXITED;
}

static void make_ready(int tid) {
    kthread_t *th = &g_threads[tid];
    th->state = K_READY;
    th->seq = ++g_seq;
    th->reseq = 0;
}

static void detach_from_queues(int tid) {
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) q_remove(g_locks[i].q, &g_locks[i].qlen, tid);
    for (i = 0; i < K_MAX_CONDS; i++) q_remove(g_conds[i].q, &g_conds[i].qlen, tid);
    for (i = 0; i < K_MAX_THREADS; i++) {
        q_remove(g_threads[i].join_q, &g_threads[i].join_len, tid);
    }
}

static int pick_ready(void) {
    int best = K_TID_NONE;
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        kthread_t *th = &g_threads[i];
        if (th->state != K_READY) continue;
        if (best < 0 || th->seq < g_threads[best].seq ||
            (th->seq == g_threads[best].seq && i < best)) {
            best = i;
        }
    }
    return best;
}

/* Hand ownership of a lock to a thread and make that thread runnable.
 * A thread that is already READY keeps its original ready time. */
static void lock_handoff(klock_t *lk, int tid) {
    kthread_t *th = &g_threads[tid];
    lk->owner = tid;
    th->woken = 1;
    if (th->state != K_READY) make_ready(tid);
}

/* ------------------------------------------------------------------ */
/* kernel lifecycle                                                    */
/* ------------------------------------------------------------------ */

void k_init(void) {
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        kthread_t *th = &g_threads[i];
        th->fn = NULL;
        th->arg = NULL;
        th->state = K_UNUSED;
        th->seq = 0;
        th->reseq = 0;
        th->wait_kind = W_NONE;
        th->wait_obj = K_TID_NONE;
        th->wait_lock = K_TID_NONE;
        th->cond_pending = K_HANDLE_NONE;
        th->cond_lock = K_HANDLE_NONE;
        th->woken = 0;
        th->join_len = 0;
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
    g_seq = 0;
    g_current = K_TID_NONE;
    g_in_step = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int i;
    if (fn == NULL) return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        kthread_t *th = &g_threads[i];
        if (th->state == K_UNUSED || th->state == K_EXITED) {
            th->fn = fn;
            th->arg = arg;
            th->state = K_READY;
            th->seq = ++g_seq;
            th->reseq = 0;
            th->wait_kind = W_NONE;
            th->wait_obj = K_TID_NONE;
            th->wait_lock = K_TID_NONE;
            th->cond_pending = K_HANDLE_NONE;
            th->cond_lock = K_HANDLE_NONE;
            th->woken = 0;
            th->join_len = 0;
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return g_threads[tid].state;
}

int k_current(void) {
    if (!g_in_step) return K_TID_NONE;
    return g_current;
}

int k_run(int max_steps) {
    int steps = 0;
    if (max_steps < 0) return -1;
    if (g_in_step) return 0; /* no nested stepping */
    while (steps < max_steps) {
        int t = pick_ready();
        kthread_t *th;
        if (t < 0) break;
        th = &g_threads[t];
        th->reseq = 0;
        g_current = t;
        g_in_step = 1;
        th->fn(th->arg);
        g_in_step = 0;
        g_current = K_TID_NONE;
        if (th->state == K_READY && !th->reseq) {
            th->seq = ++g_seq;
        }
        steps++;
    }
    return steps;
}

void k_yield(void) {
    kthread_t *th;
    if (!in_step_ctx()) return;
    th = &g_threads[g_current];
    if (th->state != K_READY) return;
    th->seq = ++g_seq;
    th->reseq = 1;
}

void k_exit(void) {
    int t, i;
    kthread_t *th;
    if (!in_step_ctx()) return;
    t = g_current;
    th = &g_threads[t];
    if (th->state == K_EXITED) return;

    detach_from_queues(t);

    th->state = K_EXITED;
    th->wait_kind = W_NONE;
    th->wait_obj = K_TID_NONE;
    th->wait_lock = K_TID_NONE;
    th->cond_pending = K_HANDLE_NONE;
    th->cond_lock = K_HANDLE_NONE;
    th->woken = 0;

    /* Wake everyone blocked in join(this tid), oldest first.  Their join
     * completion is remembered (woken = 1) even if the slot is reused. */
    for (i = 0; i < th->join_len; i++) {
        int j = th->join_q[i];
        kthread_t *jt = &g_threads[j];
        if (jt->wait_kind == W_JOIN && jt->wait_obj == t) {
            jt->woken = 1;
            make_ready(j);
        }
    }
    th->join_len = 0;
}

int k_join(int tid) {
    kthread_t *th, *tt;

    if (!in_step_ctx()) return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS) return -K_EINVAL;
    if (tid == g_current) return -K_EINVAL;

    th = &g_threads[g_current];

    if (th->wait_kind == W_JOIN && th->wait_obj == tid) {
        if (th->woken) {
            th->wait_kind = W_NONE;
            th->wait_obj = K_TID_NONE;
            th->woken = 0;
            return 0;
        }
        th->state = K_BLOCKED;
        return K_PENDING;
    }

    tt = &g_threads[tid];
    if (tt->state == K_UNUSED) return -K_EINVAL;
    if (tt->state == K_EXITED) return 0;

    q_push_back(tt->join_q, &tt->join_len, g_current);
    th->wait_kind = W_JOIN;
    th->wait_obj = tid;
    th->woken = 0;
    th->state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* locks                                                               */
/* ------------------------------------------------------------------ */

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
    kthread_t *th;
    klock_t *lk;

    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used) return -K_EINVAL;
    if (!in_step_ctx()) return -K_EINVAL;

    th = &g_threads[g_current];
    lk = &g_locks[lock];

    /* Retry of a call that previously returned K_PENDING. */
    if (th->wait_kind == W_LOCK && th->wait_obj == lock) {
        if (lk->owner == g_current) {
            th->wait_kind = W_NONE;
            th->wait_obj = K_TID_NONE;
            th->woken = 0;
            return 0;
        }
        th->state = K_BLOCKED;
        return K_PENDING;
    }

    if (lk->owner == g_current) return 0;
    if (lk->owner == K_TID_NONE && lk->qlen == 0) {
        lk->owner = g_current;
        return 0;
    }

    q_push_back(lk->q, &lk->qlen, g_current);
    th->wait_kind = W_LOCK;
    th->wait_obj = lock;
    th->woken = 0;
    th->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    klock_t *lk;

    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used) return -K_EINVAL;
    if (!in_step_ctx()) return -K_EINVAL;

    lk = &g_locks[lock];
    if (lk->owner != g_current) return -K_EPERM;

    if (lk->qlen > 0) {
        int next = q_pop_front(lk->q, &lk->qlen);
        lock_handoff(lk, next);
    } else {
        lk->owner = K_TID_NONE;
    }
    return 0;
}

int k_lock_destroy(int lock) {
    klock_t *lk;

    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used) return -K_EINVAL;

    lk = &g_locks[lock];
    if (lk->owner != K_TID_NONE || lk->qlen != 0) return -K_EBUSY;

    lk->used = 0;
    lk->owner = K_TID_NONE;
    lk->qlen = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used) return K_TID_NONE;
    return g_locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* condition variables                                                 */
/* ------------------------------------------------------------------ */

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

/* Release the lock held by the caller, per the lock-release rules. */
static void release_owned_lock(klock_t *lk) {
    if (lk->qlen > 0) {
        int next = q_pop_front(lk->q, &lk->qlen);
        lock_handoff(lk, next);
    } else {
        lk->owner = K_TID_NONE;
    }
}

int k_cond_wait(int cond, int lock) {
    kthread_t *th;
    klock_t *lk;
    kcond_t *cd;

    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used) return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used) return -K_EINVAL;
    if (!in_step_ctx()) return -K_EINVAL;

    th = &g_threads[g_current];
    lk = &g_locks[lock];
    cd = &g_conds[cond];

    /* Retry of a wait that was signalled.  The condition state is tracked
     * separately from wait_kind because the caller may retry
     * k_lock_acquire() before retrying k_cond_wait(); that acquire belongs
     * to the re-acquisition phase of this same wait and must not discard it. */
    if (th->cond_pending == cond && th->cond_lock == lock) {
        if (lk->owner == g_current) {
            th->cond_pending = K_HANDLE_NONE;
            th->cond_lock = K_HANDLE_NONE;
            th->wait_kind = W_NONE;
            th->wait_obj = K_TID_NONE;
            th->wait_lock = K_TID_NONE;
            th->woken = 0;
            return 0;
        }
        /* Signalled, but the lock has not been handed over yet: stay
         * queued on the lock and block again. */
        th->state = K_BLOCKED;
        return K_PENDING;
    }

    /* First wait: the caller must own the lock. */
    if (lk->owner != g_current) return -K_EINVAL;

    q_push_back(cd->q, &cd->qlen, g_current);
    th->cond_pending = cond;
    th->cond_lock = lock;
    th->wait_kind = W_COND;
    th->wait_obj = cond;
    th->wait_lock = lock;
    th->woken = 0;
    th->state = K_BLOCKED;

    release_owned_lock(lk);
    return K_PENDING;
}

/* Move one signalled waiter onto its lock.  If the lock is idle the waiter
 * takes ownership right away and becomes runnable.  Otherwise the waiter is
 * only queued (at `pos`) and stays BLOCKED: the two-step handover is
 * completed later by k_lock_release(), which hands it the ownership and makes
 * it READY; only then may its k_cond_wait() retry return 0. */
static void wake_cond_waiter(int tid, int pos, int *pos_slot) {
    kthread_t *wt = &g_threads[tid];
    int li = wt->wait_lock;

    if (li >= 0 && li < K_MAX_LOCKS && g_locks[li].used) {
        klock_t *lk = &g_locks[li];
        if (lk->owner == K_TID_NONE) {
            lk->owner = tid;
            wt->woken = 1;
            make_ready(tid);
        } else {
            q_insert(lk->q, &lk->qlen, pos, tid);
            if (pos_slot != NULL) (*pos_slot)++;
            /* The lock has not been released yet: the signalled waiter must
             * keep waiting for the release handover instead of being made
             * runnable now. */
            wt->woken = 0;
            wt->state = K_BLOCKED;
        }
        return;
    }
    wt->woken = 1;
    make_ready(tid);
}

int k_cond_signal(int cond) {
    kcond_t *cd;
    int w;

    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used) return -K_EINVAL;

    cd = &g_conds[cond];
    if (cd->qlen == 0) return 0; /* signals are not remembered */

    w = q_pop_front(cd->q, &cd->qlen);
    wake_cond_waiter(w, 0, NULL);
    return 0;
}

int k_cond_broadcast(int cond) {
    kcond_t *cd;
    int tmp[K_MAX_THREADS];
    int pos[K_MAX_LOCKS];
    int n, i;

    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used) return -K_EINVAL;

    cd = &g_conds[cond];
    if (cd->qlen == 0) return 0;

    n = cd->qlen;
    for (i = 0; i < n; i++) tmp[i] = cd->q[i];
    cd->qlen = 0;
    for (i = 0; i < K_MAX_LOCKS; i++) pos[i] = 0;

    for (i = 0; i < n; i++) {
        int w = tmp[i];
        int li = g_threads[w].wait_lock;
        if (li >= 0 && li < K_MAX_LOCKS) {
            wake_cond_waiter(w, pos[li], &pos[li]);
        } else {
            wake_cond_waiter(w, 0, NULL);
        }
    }
    return 0;
}

int k_cond_destroy(int cond) {
    kcond_t *cd;

    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used) return -K_EINVAL;

    cd = &g_conds[cond];
    if (cd->qlen != 0) return -K_EBUSY;

    cd->used = 0;
    cd->qlen = 0;
    return 0;
}
