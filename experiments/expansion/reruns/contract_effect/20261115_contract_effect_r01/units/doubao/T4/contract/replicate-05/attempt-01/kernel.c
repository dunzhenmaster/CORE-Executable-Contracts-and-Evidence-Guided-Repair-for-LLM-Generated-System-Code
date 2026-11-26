#include "kernel.h"

/*
 * Deterministic cooperative kernel, single-file implementation.
 * All bookkeeping lives in fixed-size static tables; no allocator, threads,
 * signals, atomics or barriers are used.
 */

#define BL_NONE 0
#define BL_LOCK 1
#define BL_COND 2
#define BL_JOIN 3

struct tcb {
    int state;                 /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;
    int block_type;            /* BL_* while K_BLOCKED */
    int cond_waiting;          /* cond handle, or -1 */
    int cond_wait_lock;        /* lock associated with the cond wait, or -1 */
    int wait_resume;           /* 1: woken cond waiter that already owns the lock */
};

struct lock_obj {
    int used;
    int owner;                 /* tid or K_TID_NONE */
    int q[K_MAX_THREADS];      /* FIFO waiter queue, q[0] is head */
    int n;
};

struct cond_obj {
    int used;
    int q[K_MAX_THREADS];      /* FIFO waiter queue, q[0] is head */
    int n;
};

static struct tcb T[K_MAX_THREADS];
static struct lock_obj LK[K_MAX_LOCKS];
static struct cond_obj CD[K_MAX_CONDS];

static int rq[K_MAX_THREADS]; /* READY FIFO queue, rq[0] is head */
static int rq_n;
static int current;           /* tid inside a step, K_TID_NONE otherwise */

static int joinq[K_MAX_THREADS][K_MAX_THREADS];
static int join_n[K_MAX_THREADS];

/* ---------- small queue helpers ---------- */

static int in_step(void) { return current != K_TID_NONE; }

static int valid_lock(int h) {
    return h >= 0 && h < K_MAX_LOCKS && LK[h].used;
}

static int valid_cond(int h) {
    return h >= 0 && h < K_MAX_CONDS && CD[h].used;
}

static void rq_push(int tid) { rq[rq_n++] = tid; }

static int lk_has(int L, int tid) {
    for (int i = 0; i < LK[L].n; i++)
        if (LK[L].q[i] == tid) return 1;
    return 0;
}

static void lk_push_front_group(int L, const int *ids, int cnt) {
    for (int i = LK[L].n - 1; i >= 0; i--)
        LK[L].q[i + cnt] = LK[L].q[i];
    for (int i = 0; i < cnt; i++)
        LK[L].q[i] = ids[i];
    LK[L].n += cnt;
}

static int lk_pop_front(int L) {
    int tid = LK[L].q[0];
    for (int i = 1; i < LK[L].n; i++)
        LK[L].q[i - 1] = LK[L].q[i];
    LK[L].n--;
    return tid;
}

static int cd_has(int C, int tid) {
    for (int i = 0; i < CD[C].n; i++)
        if (CD[C].q[i] == tid) return 1;
    return 0;
}

static int cd_pop_front(int C) {
    int tid = CD[C].q[0];
    for (int i = 1; i < CD[C].n; i++)
        CD[C].q[i - 1] = CD[C].q[i];
    CD[C].n--;
    return tid;
}

static int join_has(int target, int tid) {
    for (int i = 0; i < join_n[target]; i++)
        if (joinq[target][i] == tid) return 1;
    return 0;
}

/* Give an already-queued lock waiter ownership and make it READY. */
static void grant_lock(int L, int tid) {
    LK[L].owner = tid;
    T[tid].state = K_READY;
    T[tid].block_type = BL_NONE;
    if (T[tid].cond_waiting != -1)
        T[tid].wait_resume = 1;
    rq_push(tid);
}

/* Owner releases: hand ownership to the head waiter, or free the lock. */
static void release_lock_handoff(int L) {
    if (LK[L].n > 0) {
        int tid = lk_pop_front(L);
        grant_lock(L, tid);
    } else {
        LK[L].owner = K_TID_NONE;
    }
}

/* Move a signalled cond waiter to the front of its lock queue. */
static void move_waiter_to_lock(int tid) {
    int L = T[tid].cond_wait_lock;
    T[tid].state = K_BLOCKED;
    T[tid].block_type = BL_LOCK;
    lk_push_front_group(L, &tid, 1);
    if (LK[L].owner == K_TID_NONE) {
        int head = lk_pop_front(L);
        grant_lock(L, head);
    }
}

static void wake_joiners(int target) {
    for (int i = 0; i < join_n[target]; i++) {
        int tid = joinq[target][i];
        T[tid].state = K_READY;
        T[tid].block_type = BL_NONE;
        rq_push(tid);
    }
    join_n[target] = 0;
}

/* ---------- lifecycle ---------- */

void k_init(void) {
    for (int i = 0; i < K_MAX_THREADS; i++) {
        T[i].state = K_UNUSED;
        T[i].fn = 0;
        T[i].arg = 0;
        T[i].block_type = BL_NONE;
        T[i].cond_waiting = -1;
        T[i].cond_wait_lock = -1;
        T[i].wait_resume = 0;
        join_n[i] = 0;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        LK[i].used = 0;
        LK[i].owner = K_TID_NONE;
        LK[i].n = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        CD[i].used = 0;
        CD[i].n = 0;
    }
    rq_n = 0;
    current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg) {
    if (fn == 0) return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        /* An exited thread's slot is reusable (contract §1). */
        if (T[i].state == K_UNUSED || T[i].state == K_EXITED) {
            T[i].fn = fn;
            T[i].arg = arg;
            T[i].state = K_READY;
            T[i].block_type = BL_NONE;
            T[i].cond_waiting = -1;
            T[i].cond_wait_lock = -1;
            T[i].wait_resume = 0;
            join_n[i] = 0;
            rq_push(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return T[tid].state;
}

int k_current(void) { return current; }

int k_run(int max_steps) {
    if (max_steps < 0) return -1;
    int steps = 0;
    while (steps < max_steps && rq_n > 0) {
        int tid = rq[0];
        for (int i = 1; i < rq_n; i++)
            rq[i - 1] = rq[i];
        rq_n--;

        current = tid;
        T[tid].fn(T[tid].arg);
        current = K_TID_NONE;
        steps++;

        if (T[tid].state == K_READY) {
            /* Covers plain return and k_yield(): nothing else can move
             * during the step, so appending now is the same as appending
             * at the yield point. */
            rq_push(tid);
        } else if (T[tid].state == K_EXITED) {
            wake_joiners(tid);
        }
        /* K_BLOCKED: stays off the READY queue until woken. */
    }
    return steps;
}

void k_yield(void) {
    /* Requeue to the tail is performed when the step ends; see k_run(). */
}

void k_exit(void) {
    if (!in_step()) return;
    T[current].state = K_EXITED;
    T[current].block_type = BL_NONE;
}

int k_join(int tid) {
    if (!in_step()) return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS) return -K_EINVAL;
    if (T[tid].state == K_UNUSED) return -K_EINVAL;
    if (tid == current) return -K_EINVAL;
    if (T[tid].state == K_EXITED) return 0;

    int me = current;
    if (!join_has(tid, me))
        joinq[tid][join_n[tid]++] = me;
    T[me].state = K_BLOCKED;
    T[me].block_type = BL_JOIN;
    return K_PENDING;
}

/* ---------- locks ---------- */

int k_lock_create(void) {
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!LK[i].used) {
            LK[i].used = 1;
            LK[i].owner = K_TID_NONE;
            LK[i].n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    if (!in_step()) return -K_EINVAL;
    if (!valid_lock(lock)) return -K_EINVAL;

    int me = current;
    if (LK[lock].owner == K_TID_NONE) {
        LK[lock].owner = me;
        return 0;
    }
    /* The owner is never placed in its own wait queue. */
    if (LK[lock].owner == me) return 0;

    if (!lk_has(lock, me))
        LK[lock].q[LK[lock].n++] = me;
    T[me].state = K_BLOCKED;
    T[me].block_type = BL_LOCK;
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (!in_step()) return -K_EINVAL;
    if (!valid_lock(lock)) return -K_EINVAL;
    if (LK[lock].owner != current) return -K_EPERM;
    release_lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (!valid_lock(lock)) return -K_EINVAL;
    if (LK[lock].owner != K_TID_NONE || LK[lock].n != 0)
        return -K_EBUSY;
    LK[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!valid_lock(lock)) return K_TID_NONE;
    return LK[lock].owner;
}

/* ---------- condition variables ---------- */

int k_cond_create(void) {
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!CD[i].used) {
            CD[i].used = 1;
            CD[i].n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    if (!in_step()) return -K_EINVAL;
    if (!valid_cond(cond) || !valid_lock(lock)) return -K_EINVAL;

    int me = current;
    if (LK[lock].owner != me) return -K_EINVAL;

    /* Retry after being woken: the lock has been re-acquired. */
    if (T[me].wait_resume) {
        T[me].wait_resume = 0;
        T[me].cond_waiting = -1;
        T[me].cond_wait_lock = -1;
        return 0;
    }

    T[me].cond_waiting = cond;
    T[me].cond_wait_lock = lock;
    if (!cd_has(cond, me))
        CD[cond].q[CD[cond].n++] = me;
    T[me].state = K_BLOCKED;
    T[me].block_type = BL_COND;

    /* Release the lock, handing it to the lock queue head if any. */
    release_lock_handoff(lock);
    return K_PENDING;
}

int k_cond_signal(int cond) {
    if (!valid_cond(cond)) return -K_EINVAL;
    if (CD[cond].n == 0) return 0; /* no waiter: not remembered */

    int tid = cd_pop_front(cond);
    move_waiter_to_lock(tid);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (!valid_cond(cond)) return -K_EINVAL;
    if (CD[cond].n == 0) return 0;

    int ids[K_MAX_THREADS];
    int n = CD[cond].n;
    for (int i = 0; i < n; i++)
        ids[i] = CD[cond].q[i];
    CD[cond].n = 0;

    /* Move every waiter to its lock queue. Waiters sharing a lock are
     * inserted as one group at the front, preserving their FIFO order. */
    int marked[K_MAX_LOCKS] = {0};
    for (int i = 0; i < n; i++) {
        int tid = ids[i];
        int L = T[tid].cond_wait_lock;
        T[tid].state = K_BLOCKED;
        T[tid].block_type = BL_LOCK;
        if (!marked[L]) {
            int grp[K_MAX_THREADS];
            int gn = 0;
            for (int j = i; j < n; j++) {
                if (T[ids[j]].cond_wait_lock == L)
                    grp[gn++] = ids[j];
            }
            lk_push_front_group(L, grp, gn);
            marked[L] = 1;
        }
    }

    /* A free lock is taken by its new head only; the rest stay blocked. */
    for (int L = 0; L < K_MAX_LOCKS; L++) {
        if (marked[L] && LK[L].owner == K_TID_NONE) {
            int head = lk_pop_front(L);
            grant_lock(L, head);
        }
    }
    return 0;
}

int k_cond_destroy(int cond) {
    if (!valid_cond(cond)) return -K_EINVAL;
    if (CD[cond].n != 0) return -K_EBUSY;
    CD[cond].used = 0;
    return 0;
}
