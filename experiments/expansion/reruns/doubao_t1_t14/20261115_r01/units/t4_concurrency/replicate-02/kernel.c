#include "kernel.h"

#include <string.h>

/*
 * Deterministic cooperative kernel.  All state lives in fixed-size static
 * tables: one thread table, one lock table, one condition-variable table and
 * a single FIFO READY queue.  There is no allocation, no real threading and
 * no I/O.
 */

/* Why a blocked thread is blocked. */
enum {
    B_NONE = 0,      /* running / ready, not waiting on anything      */
    B_LOCK,          /* queued on a lock (thread.wait_lock)           */
    B_COND,          /* queued on a cond  (thread.wait_cond)          */
    B_COND_LOCK,     /* signaled: queued on the lock again            */
    B_JOIN           /* waiting for thread thread.join_target to exit */
};

typedef struct {
    int         state;       /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void       *arg;
    int         kind;        /* one of the B_* values                     */
    int         wait_lock;   /* lock handle involved, or -1               */
    int         wait_cond;   /* cond handle involved, or -1               */
    int         join_target; /* tid joined on, or -1                      */
    int         granted;     /* lock handed over; next call returns 0     */
} k_thread;

typedef struct {
    int used;
    int owner;              /* tid, or K_TID_NONE                        */
    int q[K_MAX_THREADS];   /* FIFO of tids waiting on this lock         */
    int qn;
} k_lock_obj;

typedef struct {
    int used;
    int q[K_MAX_THREADS];   /* FIFO of tids waiting on this cond         */
    int qn;
} k_cond_obj;

static k_thread   threads[K_MAX_THREADS];
static k_lock_obj locks[K_MAX_LOCKS];
static k_cond_obj conds[K_MAX_CONDS];
static int        ready_q[K_MAX_THREADS];
static int        ready_n;
static int        current_tid = K_TID_NONE;

/* ---- READY queue ----------------------------------------------------- */

static void rq_push(int tid) {
    ready_q[ready_n++] = tid;
}

static int rq_pop_front(void) {
    int tid = ready_q[0];
    ready_n--;
    memmove(ready_q, ready_q + 1, (size_t)ready_n * sizeof(ready_q[0]));
    return tid;
}

static void rq_remove(int tid) {
    for (int i = 0; i < ready_n; i++) {
        if (ready_q[i] == tid) {
            ready_n--;
            memmove(ready_q + i, ready_q + i + 1,
                    (size_t)(ready_n - i) * sizeof(ready_q[0]));
            return;
        }
    }
}

/* Push a batch of simultaneously woken tids; equal ages tie-break to the
 * lower tid, so sort ascending before appending. */
static void rq_push_batch(int *tids, int n) {
    for (int i = 1; i < n; i++) {
        int key = tids[i], j = i - 1;
        while (j >= 0 && tids[j] > key) {
            tids[j + 1] = tids[j];
            j--;
        }
        tids[j + 1] = key;
    }
    for (int i = 0; i < n; i++) rq_push(tids[i]);
}

/* ---- lock waiter queue ---------------------------------------------- */

static void lq_push_back(k_lock_obj *lk, int tid) {
    lk->q[lk->qn++] = tid;
}

static void lq_push_front(k_lock_obj *lk, int tid) {
    memmove(lk->q + 1, lk->q, (size_t)lk->qn * sizeof(lk->q[0]));
    lk->q[0] = tid;
    lk->qn++;
}

static int lq_pop_front(k_lock_obj *lk) {
    int tid = lk->q[0];
    lk->qn--;
    memmove(lk->q, lk->q + 1, (size_t)lk->qn * sizeof(lk->q[0]));
    return tid;
}

/* ---- cond waiter queue ---------------------------------------------- */

static void cq_push_back(k_cond_obj *co, int tid) {
    co->q[co->qn++] = tid;
}

static int cq_pop_front(k_cond_obj *co) {
    int tid = co->q[0];
    co->qn--;
    memmove(co->q, co->q + 1, (size_t)co->qn * sizeof(co->q[0]));
    return tid;
}

/* ---- validation ------------------------------------------------------ */

static int lock_valid(int h) {
    return h >= 0 && h < K_MAX_LOCKS && locks[h].used;
}

static int cond_valid(int h) {
    return h >= 0 && h < K_MAX_CONDS && conds[h].used;
}

/* ---- internals ------------------------------------------------------- */

/* Release-side handoff: give the lock to its longest-waiting queued
 * thread, or free it if nobody waits.  The chosen thread is marked
 * "granted" so its retried k_lock_acquire()/k_cond_wait() returns 0.
 * It may already be READY (a signaled cond waiter that has not run yet),
 * in which case it must not be inserted into the READY queue twice. */
static void lock_handoff(int lh) {
    k_lock_obj *lk = &locks[lh];
    if (lk->qn > 0) {
        int w = lq_pop_front(lk);
        k_thread *wt = &threads[w];
        lk->owner = w;
        wt->kind = B_NONE;
        wt->granted = 1;
        wt->wait_lock = lh;
        if (wt->state != K_READY) {
            wt->state = K_READY;
            rq_push(w);
        }
    } else {
        lk->owner = K_TID_NONE;
    }
}

/* Move one cond waiter onto its lock: directly granted when the lock is
 * free, otherwise inserted at the front of the lock's waiter queue.
 * The caller has already removed the thread from the cond queue. */
static void cond_attach_to_lock(int w) {
    k_thread *wt = &threads[w];
    int lh = wt->wait_lock;
    k_lock_obj *lk = &locks[lh];

    wt->wait_cond = -1;
    if (lk->owner == K_TID_NONE) {
        /* A free lock has an empty waiter queue: grant immediately. */
        lk->owner = w;
        wt->kind = B_NONE;
        wt->granted = 1;
    } else {
        lq_push_front(lk, w);
        wt->kind = B_COND_LOCK;
    }
    wt->state = K_READY;
}

/* ---- lifecycle ------------------------------------------------------- */

void k_init(void) {
    memset(threads, 0, sizeof(threads));
    memset(locks, 0, sizeof(locks));
    memset(conds, 0, sizeof(conds));
    ready_n = 0;
    current_tid = K_TID_NONE;
    for (int i = 0; i < K_MAX_LOCKS; i++) locks[i].owner = K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        threads[i].wait_lock = -1;
        threads[i].wait_cond = -1;
        threads[i].join_target = -1;
    }
}

int k_spawn(k_thread_fn fn, void *arg) {
    if (fn == NULL) return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED ||
            threads[i].state == K_EXITED) {
            k_thread *t = &threads[i];
            memset(t, 0, sizeof(*t));
            t->state = K_READY;
            t->fn = fn;
            t->arg = arg;
            t->wait_lock = -1;
            t->wait_cond = -1;
            t->join_target = -1;
            rq_push(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return threads[tid].state;
}

int k_current(void) {
    return current_tid;
}

int k_run(int max_steps) {
    if (max_steps < 0) return -1;
    int done = 0;
    while (done < max_steps && ready_n > 0) {
        int tid = rq_pop_front();
        k_thread *t = &threads[tid];
        current_tid = tid;
        t->fn(t->arg);
        current_tid = K_TID_NONE;
        /* A thread that simply returns (or called k_yield) goes to the
         * back of the READY queue; blocked/exited threads stay out. */
        if (t->state == K_READY) rq_push(tid);
        done++;
    }
    return done;
}

void k_yield(void) {
    /* The end-of-step rotation in k_run() moves the running thread to the
     * back of the READY queue, which is exactly the yield semantics. */
}

void k_exit(void) {
    int tid = current_tid;
    if (tid == K_TID_NONE) return;

    k_thread *t = &threads[tid];

    /* Detach from any lock/cond the caller is queued on, and hand off any
     * lock it still owns so its waiters are not deadlocked. */
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        k_lock_obj *lk = &locks[i];
        if (lk->used && lk->owner == tid) {
            lk->owner = K_TID_NONE;
            lock_handoff(i);
        } else if (lk->used) {
            for (int j = 0; j < lk->qn; j++) {
                if (lk->q[j] == tid) {
                    lk->qn--;
                    memmove(lk->q + j, lk->q + j + 1,
                            (size_t)(lk->qn - j) * sizeof(lk->q[0]));
                    break;
                }
            }
        }
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        k_cond_obj *co = &conds[i];
        if (!co->used) continue;
        for (int j = 0; j < co->qn; j++) {
            if (co->q[j] == tid) {
                co->qn--;
                memmove(co->q + j, co->q + j + 1,
                        (size_t)(co->qn - j) * sizeof(co->q[0]));
                break;
            }
        }
    }

    t->state = K_EXITED;
    t->kind = B_NONE;
    t->wait_lock = -1;
    t->wait_cond = -1;
    rq_remove(tid);

    /* Wake every joiner; simultaneous wakes are tid-ordered. */
    int wake[K_MAX_THREADS];
    int n = 0;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        k_thread *o = &threads[i];
        if (o->state == K_BLOCKED && o->kind == B_JOIN &&
            o->join_target == tid) {
            o->kind = B_NONE;
            o->join_target = -1;
            o->state = K_READY;
            wake[n++] = i;
        }
    }
    rq_push_batch(wake, n);
}

int k_join(int tid) {
    if (current_tid == K_TID_NONE) return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS ||
        threads[tid].state == K_UNUSED) {
        return -K_EINVAL;
    }
    if (tid == current_tid) return -K_EINVAL;
    if (threads[tid].state == K_EXITED) return 0;

    k_thread *t = &threads[current_tid];
    t->kind = B_JOIN;
    t->join_target = tid;
    t->state = K_BLOCKED;
    return K_PENDING;
}

/* ---- locks ----------------------------------------------------------- */

int k_lock_create(void) {
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].used) {
            locks[i].used = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    if (!lock_valid(lock)) return -K_EINVAL;
    if (current_tid == K_TID_NONE) return -K_EINVAL;

    int tid = current_tid;
    k_thread *t = &threads[tid];
    k_lock_obj *lk = &locks[lock];

    /* Retry after the lock was handed to this thread. */
    if (t->granted && t->wait_lock == lock) {
        t->granted = 0;
        t->wait_lock = -1;
        return 0;
    }

    if (lk->owner == K_TID_NONE) {
        lk->owner = tid;
        return 0;
    }

    t->kind = B_LOCK;
    t->wait_lock = lock;
    t->state = K_BLOCKED;
    lq_push_back(lk, tid);
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (!lock_valid(lock)) return -K_EINVAL;
    k_lock_obj *lk = &locks[lock];
    if (lk->owner != current_tid) return -K_EPERM;
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (!lock_valid(lock)) return -K_EINVAL;
    k_lock_obj *lk = &locks[lock];
    if (lk->owner != K_TID_NONE || lk->qn > 0) return -K_EBUSY;
    lk->used = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_valid(lock)) return K_TID_NONE;
    return locks[lock].owner;
}

/* ---- condition variables -------------------------------------------- */

int k_cond_create(void) {
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].used) {
            conds[i].used = 1;
            conds[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    if (!cond_valid(cond) || !lock_valid(lock)) return -K_EINVAL;
    if (current_tid == K_TID_NONE) return -K_EINVAL;

    int tid = current_tid;
    k_thread *t = &threads[tid];
    k_lock_obj *lk = &locks[lock];

    /* The lock was handed back: the wait completes. */
    if (t->granted && t->wait_lock == lock) {
        t->granted = 0;
        t->kind = B_NONE;
        t->wait_lock = -1;
        t->wait_cond = -1;
        return 0;
    }

    /* Signaled but the lock has not been released yet: re-block, keeping
     * the front position in the lock's queue. */
    if (t->kind == B_COND_LOCK) {
        t->state = K_BLOCKED;
        return K_PENDING;
    }

    /* A first-time wait must be entered by the owner of the lock. */
    if (lk->owner != tid) return -K_EINVAL;

    /* Release the lock (the handoff may wake another thread), then block
     * on the condition. */
    t->kind = B_COND;
    t->wait_cond = cond;
    t->wait_lock = lock;
    t->state = K_BLOCKED;
    lock_handoff(lock);
    cq_push_back(&conds[cond], tid);
    return K_PENDING;
}

int k_cond_signal(int cond) {
    if (!cond_valid(cond)) return 0;
    k_cond_obj *co = &conds[cond];
    if (co->qn == 0) return 0;

    int w = cq_pop_front(co);
    cond_attach_to_lock(w);
    rq_push(w);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (!cond_valid(cond)) return 0;
    k_cond_obj *co = &conds[cond];
    int n = co->qn;
    if (n == 0) return 0;

    int tmp[K_MAX_THREADS] = {0};
    for (int i = 0; i < n; i++) tmp[i] = cq_pop_front(co);

    int lh = threads[tmp[0]].wait_lock;
    k_lock_obj *lk = &locks[lh];
    int start = 0;

    /* If the lock is free its waiter queue is empty: the FIFO-first
     * waiter receives it immediately. */
    if (lk->owner == K_TID_NONE) {
        int w = tmp[0];
        k_thread *wt = &threads[w];
        lk->owner = w;
        wt->kind = B_NONE;
        wt->granted = 1;
        wt->wait_cond = -1;
        wt->state = K_READY;
        start = 1;
    }

    /* Every remaining waiter goes to the front of the lock queue, in
     * FIFO order: insert back-to-front so tmp[start] ends up first. */
    for (int i = n - 1; i >= start; i--) {
        int w = tmp[i];
        k_thread *wt = &threads[w];
        wt->wait_cond = -1;
        wt->kind = B_COND_LOCK;
        wt->state = K_READY;
        lq_push_front(lk, w);
    }

    /* All woken threads become READY together; equal ages tie-break to
     * the lower tid. */
    int wake[K_MAX_THREADS];
    for (int i = 0; i < n; i++) wake[i] = tmp[i];
    rq_push_batch(wake, n);
    return 0;
}

int k_cond_destroy(int cond) {
    if (!cond_valid(cond)) return -K_EINVAL;
    if (conds[cond].qn > 0) return -K_EBUSY;
    conds[cond].used = 0;
    return 0;
}
