#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * All state lives in fixed-size static tables (threads, locks, condition
 * variables). Lock and condition wait queues are intrusive FIFO lists linked
 * through thread ids. READY scheduling order is tracked with a monotonically
 * increasing sequence number assigned every time a thread (re-)enters the
 * READY set; k_run picks the smallest sequence, breaking ties by lower tid.
 */

#define B_NONE 0
#define B_LOCK 1
#define B_COND 2
#define B_JOIN 3

typedef struct {
    int used;
    k_thread_fn fn;
    void *arg;
    int state;                 /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    unsigned long seq;         /* READY age tag; smaller runs earlier */
    int block;                 /* B_NONE / B_LOCK / B_COND / B_JOIN */
    int block_lock;            /* lock handle waited on (cond wait remembers it) */
    int block_cond;            /* cond handle waited on */
    int join_tid;              /* target of a pending k_join */
    int lock_next;             /* intrusive link in a lock wait queue */
    int cond_next;             /* intrusive link in a cond wait queue */
} kthread_t;

typedef struct {
    int used;
    int owner;                 /* tid, or K_TID_NONE */
    int q_head;
    int q_tail;
} klock_t;

typedef struct {
    int used;
    int q_head;
    int q_tail;
} kcond_t;

static kthread_t T[K_MAX_THREADS];
static klock_t   L[K_MAX_LOCKS];
static kcond_t   C[K_MAX_CONDS];

static int current_tid;
static unsigned long seq_ctr;

/* ---------- small helpers ---------- */

static int valid_lock(int h) {
    return h >= 0 && h < K_MAX_LOCKS && L[h].used;
}

static int valid_cond(int h) {
    return h >= 0 && h < K_MAX_CONDS && C[h].used;
}

static void wake_ready(int t) {
    /* A thread that is already READY (e.g. a signalled cond waiter queued on
     * its lock) keeps its current position in the READY order. */
    if (T[t].state != K_READY) {
        T[t].state = K_READY;
        T[t].seq = ++seq_ctr;
    }
}

/* ---------- intrusive lock wait queue ---------- */

static void lq_push_back(int l, int t) {
    T[t].lock_next = K_TID_NONE;
    if (L[l].q_tail == K_TID_NONE) {
        L[l].q_head = L[l].q_tail = t;
    } else {
        T[L[l].q_tail].lock_next = t;
        L[l].q_tail = t;
    }
}

static void lq_push_front(int l, int t) {
    T[t].lock_next = L[l].q_head;
    L[l].q_head = t;
    if (L[l].q_tail == K_TID_NONE)
        L[l].q_tail = t;
}

static int lq_pop(int l) {
    int h = L[l].q_head;
    if (h == K_TID_NONE)
        return K_TID_NONE;
    L[l].q_head = T[h].lock_next;
    if (L[l].q_head == K_TID_NONE)
        L[l].q_tail = K_TID_NONE;
    T[h].lock_next = K_TID_NONE;
    return h;
}

static void lq_remove(int l, int t) {
    int prev = K_TID_NONE;
    for (int cur = L[l].q_head; cur != K_TID_NONE;
         prev = cur, cur = T[cur].lock_next) {
        if (cur == t) {
            if (prev == K_TID_NONE)
                L[l].q_head = T[t].lock_next;
            else
                T[prev].lock_next = T[t].lock_next;
            if (L[l].q_tail == t)
                L[l].q_tail = prev;
            T[t].lock_next = K_TID_NONE;
            return;
        }
    }
}

/* ---------- intrusive condition wait queue ---------- */

static void cq_push_back(int c, int t) {
    T[t].cond_next = K_TID_NONE;
    if (C[c].q_tail == K_TID_NONE) {
        C[c].q_head = C[c].q_tail = t;
    } else {
        T[C[c].q_tail].cond_next = t;
        C[c].q_tail = t;
    }
}

static int cq_pop(int c) {
    int h = C[c].q_head;
    if (h == K_TID_NONE)
        return K_TID_NONE;
    C[c].q_head = T[h].cond_next;
    if (C[c].q_head == K_TID_NONE)
        C[c].q_tail = K_TID_NONE;
    T[h].cond_next = K_TID_NONE;
    return h;
}

static void cq_remove(int c, int t) {
    int prev = K_TID_NONE;
    for (int cur = C[c].q_head; cur != K_TID_NONE;
         prev = cur, cur = T[cur].cond_next) {
        if (cur == t) {
            if (prev == K_TID_NONE)
                C[c].q_head = T[t].cond_next;
            else
                T[prev].cond_next = T[t].cond_next;
            if (C[c].q_tail == t)
                C[c].q_tail = prev;
            T[t].cond_next = K_TID_NONE;
            return;
        }
    }
}

/*
 * Drop ownership of a lock and hand it directly to the longest-waiting queued
 * thread, which is made READY. A merely READY thread can never overtake a
 * queued waiter because ownership is transferred here, inside release.
 */
static void lock_handoff(int l) {
    L[l].owner = K_TID_NONE;
    int t = lq_pop(l);
    if (t != K_TID_NONE) {
        L[l].owner = t;
        T[t].block = B_NONE;
        T[t].block_lock = K_HANDLE_NONE;
        wake_ready(t);
    }
}

/* ---------- lifecycle ---------- */

void k_init(void) {
    for (int i = 0; i < K_MAX_THREADS; i++) {
        T[i].used = 0;
        T[i].fn = 0;
        T[i].arg = 0;
        T[i].state = K_UNUSED;
        T[i].seq = 0;
        T[i].block = B_NONE;
        T[i].block_lock = K_HANDLE_NONE;
        T[i].block_cond = K_HANDLE_NONE;
        T[i].join_tid = K_TID_NONE;
        T[i].lock_next = K_TID_NONE;
        T[i].cond_next = K_TID_NONE;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        L[i].used = 0;
        L[i].owner = K_TID_NONE;
        L[i].q_head = L[i].q_tail = K_TID_NONE;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        C[i].used = 0;
        C[i].q_head = C[i].q_tail = K_TID_NONE;
    }
    current_tid = K_TID_NONE;
    seq_ctr = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    if (fn == 0)
        return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (!T[i].used || T[i].state == K_EXITED) {
            T[i].used = 1;
            T[i].fn = fn;
            T[i].arg = arg;
            T[i].state = K_READY;
            T[i].seq = ++seq_ctr;
            T[i].block = B_NONE;
            T[i].block_lock = K_HANDLE_NONE;
            T[i].block_cond = K_HANDLE_NONE;
            T[i].join_tid = K_TID_NONE;
            T[i].lock_next = K_TID_NONE;
            T[i].cond_next = K_TID_NONE;
            return i;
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

int k_run(int max_steps) {
    if (max_steps < 0)
        return -1;

    int steps = 0;
    while (steps < max_steps) {
        int pick = K_TID_NONE;
        for (int i = 0; i < K_MAX_THREADS; i++) {
            if (!T[i].used || T[i].state != K_READY)
                continue;
            if (pick == K_TID_NONE ||
                T[i].seq < T[pick].seq ||
                (T[i].seq == T[pick].seq && i < pick))
                pick = i;
        }
        if (pick == K_TID_NONE)
            break;

        current_tid = pick;
        T[pick].fn(T[pick].arg);
        current_tid = K_TID_NONE;

        /* A plain return (and k_yield) puts the thread at the back of the
         * READY queue; blocked and exited threads keep their new state. */
        if (T[pick].state == K_READY)
            T[pick].seq = ++seq_ctr;

        steps++;
    }
    return steps;
}

void k_yield(void) {
    /* Reaching the end of the step already re-tags the caller to the back of
     * the READY queue in k_run, so the yield request needs no extra state. */
}

void k_exit(void) {
    if (current_tid == K_TID_NONE)
        return;
    int me = current_tid;

    /* Release every lock the exiting thread still owns. */
    for (int l = 0; l < K_MAX_LOCKS; l++) {
        if (L[l].used && L[l].owner == me)
            lock_handoff(l);
    }
    /* Defensive: detach from any queue the thread could be linked in. */
    if (T[me].block == B_COND && valid_cond(T[me].block_cond))
        cq_remove(T[me].block_cond, me);
    if (T[me].block == B_LOCK && valid_lock(T[me].block_lock))
        lq_remove(T[me].block_lock, me);

    T[me].block = B_NONE;
    T[me].block_lock = K_HANDLE_NONE;
    T[me].block_cond = K_HANDLE_NONE;
    T[me].join_tid = K_TID_NONE;
    T[me].lock_next = K_TID_NONE;
    T[me].cond_next = K_TID_NONE;
    T[me].state = K_EXITED;

    /* Wake every thread blocked joining this one. */
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (T[i].used && T[i].block == B_JOIN && T[i].join_tid == me) {
            T[i].block = B_NONE;
            T[i].join_tid = K_TID_NONE;
            wake_ready(i);
        }
    }
}

int k_join(int tid) {
    if (current_tid == K_TID_NONE ||
        tid < 0 || tid >= K_MAX_THREADS ||
        !T[tid].used || tid == current_tid)
        return -K_EINVAL;

    if (T[tid].state == K_EXITED)
        return 0;

    int me = current_tid;
    T[me].block = B_JOIN;
    T[me].join_tid = tid;
    T[me].state = K_BLOCKED;
    return K_PENDING;
}

/* ---------- locks ---------- */

int k_lock_create(void) {
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!L[i].used) {
            L[i].used = 1;
            L[i].owner = K_TID_NONE;
            L[i].q_head = L[i].q_tail = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    if (current_tid == K_TID_NONE || !valid_lock(lock))
        return -K_EINVAL;
    int me = current_tid;

    if (L[lock].owner == me)
        return 0;

    if (L[lock].owner == K_TID_NONE) {
        /* A free lock has no queued waiters under the handoff invariant. */
        L[lock].owner = me;
        return 0;
    }

    /* Retry after being READY again while still queued on this lock. */
    if (T[me].block == B_LOCK && T[me].block_lock == lock)
        return K_PENDING;

    lq_push_back(lock, me);
    T[me].block = B_LOCK;
    T[me].block_lock = lock;
    T[me].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (current_tid == K_TID_NONE || !valid_lock(lock))
        return -K_EINVAL;
    if (L[lock].owner != current_tid)
        return -K_EPERM;

    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (!valid_lock(lock))
        return -K_EINVAL;
    if (L[lock].owner != K_TID_NONE || L[lock].q_head != K_TID_NONE)
        return -K_EBUSY;
    L[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!valid_lock(lock))
        return K_TID_NONE;
    return L[lock].owner;
}

/* ---------- condition variables ---------- */

int k_cond_create(void) {
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!C[i].used) {
            C[i].used = 1;
            C[i].q_head = C[i].q_tail = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    if (current_tid == K_TID_NONE || !valid_cond(cond) || !valid_lock(lock))
        return -K_EINVAL;
    int me = current_tid;
    if (L[lock].owner != me)
        return -K_EINVAL;

    /* Block on the condition first, then release the lock (which may hand it
     * directly to the lock's longest waiter). */
    T[me].block = B_COND;
    T[me].block_cond = cond;
    T[me].block_lock = lock;
    cq_push_back(cond, me);
    T[me].state = K_BLOCKED;

    lock_handoff(lock);
    return K_PENDING;
}

/* Move one popped cond waiter onto its lock; caller must have validated cond. */
static void cond_transfer(int t, int lock, int front_only) {
    T[t].block_cond = K_HANDLE_NONE;

    if (L[lock].owner == K_TID_NONE) {
        /* Lock already free: the waiter receives it immediately. */
        L[lock].owner = t;
        T[t].block = B_NONE;
        T[t].block_lock = K_HANDLE_NONE;
        wake_ready(t);
        return;
    }

    T[t].block = B_LOCK;
    T[t].block_lock = lock;
    if (front_only)
        lq_push_front(lock, t);
    else
        lq_push_back(lock, t);
    wake_ready(t);
}

int k_cond_signal(int cond) {
    if (!valid_cond(cond))
        return 0;
    int t = cq_pop(cond);
    if (t == K_TID_NONE)
        return 0;
    cond_transfer(t, T[t].block_lock, 1);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (!valid_cond(cond))
        return 0;

    int waiters[K_MAX_THREADS];
    int n = 0;
    int t;
    while ((t = cq_pop(cond)) != K_TID_NONE)
        waiters[n++] = t;
    if (n == 0)
        return 0;

    int lock = T[waiters[0]].block_lock;

    if (L[lock].owner == K_TID_NONE) {
        /* First waiter takes the free lock directly; the rest queue behind it
         * in their original FIFO order. */
        cond_transfer(waiters[0], lock, 0);
        for (int i = 1; i < n; i++)
            cond_transfer(waiters[i], lock, 0);
    } else {
        /* Splice all waiters ahead of the lock's existing queue while keeping
         * their FIFO order: reverse-order front insertion achieves that. */
        for (int i = n - 1; i >= 0; i--)
            cond_transfer(waiters[i], lock, 1);
    }
    return 0;
}

int k_cond_destroy(int cond) {
    if (!valid_cond(cond))
        return -K_EINVAL;
    if (C[cond].q_head != K_TID_NONE)
        return -K_EBUSY;
    C[cond].used = 0;
    return 0;
}
