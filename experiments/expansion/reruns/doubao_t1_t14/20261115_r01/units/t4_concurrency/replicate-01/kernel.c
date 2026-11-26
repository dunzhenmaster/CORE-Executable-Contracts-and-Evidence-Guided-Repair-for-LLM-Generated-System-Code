#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * All state lives in fixed-size static tables. A "step" is one invocation of one
 * READY thread's function. Blocking calls do not suspend C call frames: they mark
 * the caller BLOCKED (or, for cond handoff, re-queue it READY) and return
 * K_PENDING; the thread function is later re-invoked from its start and retries
 * the call, so every blocking operation is written to be idempotent on retry.
 */

enum {
    BLK_NONE = 0,
    BLK_LOCK = 1,   /* blocked_id = lock handle                                  */
    BLK_COND = 2,   /* blocked_id = cond handle, wait_lock = associated lock     */
    BLK_JOIN = 3    /* blocked_id = tid being joined                             */
};

typedef struct {
    int           used;
    k_thread_fn   fn;
    void         *arg;
    int           state;          /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    long          seq;            /* READY age tag; smaller runs first         */
    int           block_reason;   /* BLK_*                                     */
    int           block_id;       /* lock handle / cond handle / join tid      */
    int           wait_lock;      /* lock held across a k_cond_wait cycle      */
    int           cond_waiting;   /* nonzero while a cond_wait cycle is open   */
} k_thread;

typedef struct {
    int used;
    int owner;                    /* tid or K_TID_NONE                         */
    int q[K_MAX_THREADS];         /* FIFO waiter tids, head at index 0         */
    int n;
} k_lock_obj;

typedef struct {
    int used;
    int q[K_MAX_THREADS];         /* FIFO waiter tids, head at index 0         */
    int n;
} k_cond_obj;

static k_thread   T[K_MAX_THREADS];
static k_lock_obj L[K_MAX_LOCKS];
static k_cond_obj C[K_MAX_CONDS];

static int  current_tid = K_TID_NONE;
static long seq_counter = 0;

/* ------------------------------------------------------------------ */
/* Small queue helpers                                                 */
/* ------------------------------------------------------------------ */

static void q_push_tail(int *q, int *n, int tid) {
    q[*n] = tid;
    ++*n;
}

static int q_pop_head(int *q, int *n) {
    int tid = q[0];
    for (int i = 1; i < *n; ++i)
        q[i - 1] = q[i];
    --*n;
    return tid;
}

static void q_remove(int *q, int *n, int tid) {
    int w = 0;
    for (int i = 0; i < *n; ++i) {
        if (q[i] != tid)
            q[w++] = q[i];
    }
    *n = w;
}

static long tag_ready(int tid) {
    T[tid].seq = ++seq_counter;
    T[tid].state = K_READY;
    T[tid].block_reason = BLK_NONE;
    T[tid].block_id = K_HANDLE_NONE;
    return T[tid].seq;
}

/*
 * Release a lock whose owner is known to be `owner_tid` and hand ownership
 * directly to its longest-waiting queued thread, if any. The woken thread is
 * made READY; no merely-READY thread can steal the lock because ownership is
 * transferred before the lock ever becomes free.
 */
static void release_lock_handoff(int lh) {
    k_lock_obj *lk = &L[lh];
    lk->owner = K_TID_NONE;
    if (lk->n > 0) {
        int tid = q_pop_head(lk->q, &lk->n);
        lk->owner = tid;
        tag_ready(tid);
    }
}

static void wake_joiners(int exited_tid) {
    for (int i = 0; i < K_MAX_THREADS; ++i) {
        if (T[i].used && T[i].state == K_BLOCKED &&
            T[i].block_reason == BLK_JOIN &&
            T[i].block_id == exited_tid) {
            tag_ready(i);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

void k_init(void) {
    for (int i = 0; i < K_MAX_THREADS; ++i) {
        T[i].used = 0;
        T[i].fn = 0;
        T[i].arg = 0;
        T[i].state = K_UNUSED;
        T[i].seq = 0;
        T[i].block_reason = BLK_NONE;
        T[i].block_id = K_HANDLE_NONE;
        T[i].wait_lock = K_HANDLE_NONE;
        T[i].cond_waiting = 0;
    }
    for (int i = 0; i < K_MAX_LOCKS; ++i) {
        L[i].used = 0;
        L[i].owner = K_TID_NONE;
        L[i].n = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; ++i) {
        C[i].used = 0;
        C[i].n = 0;
    }
    current_tid = K_TID_NONE;
    seq_counter = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    if (fn == 0)
        return K_TID_NONE;
    for (int tid = 0; tid < K_MAX_THREADS; ++tid) {
        if (!T[tid].used) {
            T[tid].used = 1;
            T[tid].fn = fn;
            T[tid].arg = arg;
            T[tid].block_reason = BLK_NONE;
            T[tid].block_id = K_HANDLE_NONE;
            T[tid].wait_lock = K_HANDLE_NONE;
            T[tid].cond_waiting = 0;
            tag_ready(tid);
            return tid;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS || !T[tid].used)
        return K_UNUSED;
    return T[tid].state;
}

int k_current(void) {
    return current_tid;
}

/* ------------------------------------------------------------------ */
/* Scheduling                                                          */
/* ------------------------------------------------------------------ */

static int pick_ready(void) {
    int best = K_TID_NONE;
    for (int tid = 0; tid < K_MAX_THREADS; ++tid) {
        if (!T[tid].used || T[tid].state != K_READY)
            continue;
        if (best == K_TID_NONE ||
            T[tid].seq < T[best].seq ||
            (T[tid].seq == T[best].seq && tid < best))
            best = tid;
    }
    return best;
}

int k_run(int max_steps) {
    if (max_steps < 0)
        return -1;

    int executed = 0;
    while (executed < max_steps) {
        int tid = pick_ready();
        if (tid == K_TID_NONE)
            break; /* blocked threads can only be unblocked by READY ones */

        current_tid = tid;
        T[tid].fn(T[tid].arg);
        current_tid = K_TID_NONE;
        ++executed;

        /* A thread that simply returns (or yielded) goes to the back. */
        if (T[tid].used && T[tid].state == K_READY)
            T[tid].seq = ++seq_counter;
    }
    return executed;
}

void k_yield(void) {
    if (current_tid != K_TID_NONE && T[current_tid].state == K_READY)
        T[current_tid].seq = ++seq_counter;
}

void k_exit(void) {
    int tid = current_tid;
    if (tid == K_TID_NONE)
        return; /* no effect outside a step */

    /* Scrub the thread from any waiter queues so a later handoff can never
     * resurrect an exited thread as a lock owner. */
    for (int lh = 0; lh < K_MAX_LOCKS; ++lh) {
        if (L[lh].used)
            q_remove(L[lh].q, &L[lh].n, tid);
    }
    for (int ch = 0; ch < K_MAX_CONDS; ++ch) {
        if (C[ch].used)
            q_remove(C[ch].q, &C[ch].n, tid);
    }

    /* Release every lock the exiting thread still owns, with handoff. */
    for (int lh = 0; lh < K_MAX_LOCKS; ++lh) {
        if (L[lh].used && L[lh].owner == tid)
            release_lock_handoff(lh);
    }

    /* Threads joined on us can now complete their k_join(). */
    wake_joiners(tid);

    T[tid].state = K_EXITED;
    T[tid].block_reason = BLK_NONE;
    T[tid].block_id = K_HANDLE_NONE;
    T[tid].cond_waiting = 0;
}

int k_join(int tid) {
    if (current_tid == K_TID_NONE)
        return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS || !T[tid].used)
        return -K_EINVAL;
    if (tid == current_tid)
        return -K_EINVAL;
    if (T[tid].state == K_EXITED)
        return 0;

    k_thread *me = &T[current_tid];
    me->block_reason = BLK_JOIN;
    me->block_id = tid;
    me->state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* Locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void) {
    for (int lh = 0; lh < K_MAX_LOCKS; ++lh) {
        if (!L[lh].used) {
            L[lh].used = 1;
            L[lh].owner = K_TID_NONE;
            L[lh].n = 0;
            return lh;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !L[lock].used)
        return -K_EINVAL;

    k_lock_obj *lk = &L[lock];
    int me = current_tid;
    if (me == K_TID_NONE)
        return -K_EINVAL;

    if (lk->owner == K_TID_NONE) {
        lk->owner = me;
        return 0;
    }
    if (lk->owner == me)
        return 0; /* already owner: retry after handoff / re-entrant call */

    q_push_tail(lk->q, &lk->n, me);
    T[me].block_reason = BLK_LOCK;
    T[me].block_id = lock;
    T[me].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !L[lock].used)
        return -K_EINVAL;

    k_lock_obj *lk = &L[lock];
    if (current_tid == K_TID_NONE || lk->owner != current_tid)
        return -K_EPERM;

    release_lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !L[lock].used)
        return -K_EINVAL;
    if (L[lock].owner != K_TID_NONE || L[lock].n != 0)
        return -K_EBUSY;
    L[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !L[lock].used)
        return K_TID_NONE;
    return L[lock].owner;
}

/* ------------------------------------------------------------------ */
/* Condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void) {
    for (int ch = 0; ch < K_MAX_CONDS; ++ch) {
        if (!C[ch].used) {
            C[ch].used = 1;
            C[ch].n = 0;
            return ch;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    if (cond < 0 || cond >= K_MAX_CONDS || !C[cond].used)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !L[lock].used)
        return -K_EINVAL;
    if (current_tid == K_TID_NONE)
        return -K_EINVAL;
    if (L[lock].owner != current_tid)
        return -K_EINVAL;

    k_thread *me = &T[current_tid];

    /*
     * Retry after a signal/broadcast: we were moved ahead of the direct lock
     * waiters. Complete once the lock is ours or free; otherwise stay queued
     * and block until the release handoff reaches us.
     */
    if (me->cond_waiting) {
        k_lock_obj *lk = &L[lock];
        if (lk->owner == current_tid || lk->owner == K_TID_NONE) {
            q_remove(lk->q, &lk->n, current_tid);
            lk->owner = current_tid;
            me->cond_waiting = 0;
            me->wait_lock = K_HANDLE_NONE;
            me->block_reason = BLK_NONE;
            me->block_id = K_HANDLE_NONE;
            me->state = K_READY;
            return 0;
        }
        me->block_reason = BLK_LOCK;
        me->block_id = lock;
        me->state = K_BLOCKED;
        return K_PENDING;
    }

    /* First-time wait: release the lock (with handoff) and block on the cond. */
    release_lock_handoff(lock);

    me->wait_lock = lock;
    me->cond_waiting = 1;
    me->block_reason = BLK_COND;
    me->block_id = cond;
    me->state = K_BLOCKED;
    q_push_tail(C[cond].q, &C[cond].n, current_tid);
    return K_PENDING;
}

/*
 * Move up to `count` cond waiters (the FIFO head of the cond queue) into the
 * lock's queue ahead of every pre-existing direct waiter, preserving their
 * cond-FIFO order. Each waiter becomes READY; the lock's direct handoff still
 * cannot pass it, so it receives the lock once it is released.
 */
static void cond_dispatch(int cond, int count) {
    k_cond_obj *cv = &C[cond];
    if (count > cv->n)
        count = cv->n;
    if (count <= 0)
        return;

    int lh = K_HANDLE_NONE;
    int moved[K_MAX_THREADS];
    for (int i = 0; i < count; ++i) {
        int tid = q_pop_head(cv->q, &cv->n);
        moved[i] = tid;
        if (lh == K_HANDLE_NONE)
            lh = T[tid].wait_lock;
    }

    k_lock_obj *lk = &L[lh];
    for (int i = lk->n - 1; i >= 0; --i)
        lk->q[i + count] = lk->q[i];
    for (int i = 0; i < count; ++i)
        lk->q[i] = moved[i];
    lk->n += count;

    for (int i = 0; i < count; ++i) {
        int tid = moved[i];
        T[tid].block_reason = BLK_LOCK;
        T[tid].block_id = lh;
        tag_ready(tid);
    }
}

int k_cond_signal(int cond) {
    if (cond < 0 || cond >= K_MAX_CONDS || !C[cond].used)
        return 0;
    cond_dispatch(cond, 1);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (cond < 0 || cond >= K_MAX_CONDS || !C[cond].used)
        return 0;
    cond_dispatch(cond, C[cond].n);
    return 0;
}

int k_cond_destroy(int cond) {
    if (cond < 0 || cond >= K_MAX_CONDS || !C[cond].used)
        return -K_EINVAL;
    if (C[cond].n != 0)
        return -K_EBUSY;
    C[cond].used = 0;
    return 0;
}
