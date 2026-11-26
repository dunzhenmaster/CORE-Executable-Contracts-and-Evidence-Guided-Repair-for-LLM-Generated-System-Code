#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * Every thread, lock and condition variable lives in a fixed table.  There is
 * no allocator, no real concurrency and no signal handling: the caller drives
 * execution with k_run(), one thread-function invocation per step.
 *
 * Blocking calls mark the caller BLOCKED and record a pending operation in the
 * thread's slot.  The kernel wakes the thread when the operation can complete
 * (lock handed over, condition signalled, join target exited); when the thread
 * is invoked again it retries the same call and the pending record makes that
 * retry return 0 instead of blocking again.
 */

#define K_PEND_NONE 0
#define K_PEND_LOCK 1
#define K_PEND_COND 2
#define K_PEND_JOIN 3

typedef struct {
    int state;          /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;
    unsigned long seq;  /* FIFO age while READY (smaller is older) */
    int pend;           /* pending blocking operation, K_PEND_* */
    int pend_lock;      /* lock handle for K_PEND_LOCK / K_PEND_COND */
    int pend_cond;      /* condition handle for K_PEND_COND */
    int pend_tid;       /* target tid for K_PEND_JOIN */
    int join_done;      /* target exited while a join was pending */
    unsigned long join_seq; /* FIFO age of a blocked join (smaller is older) */
} thread_slot;

typedef struct {
    int used;
    int owner;          /* tid or K_TID_NONE */
    int nwait;
    int waiters[K_MAX_THREADS];  /* FIFO, index 0 is front */
} lock_slot;

typedef struct {
    int used;
    int nwait;
    int waiters[K_MAX_THREADS];  /* FIFO, index 0 is front */
} cond_slot;

static thread_slot g_threads[K_MAX_THREADS];
static lock_slot g_locks[K_MAX_LOCKS];
static cond_slot g_conds[K_MAX_CONDS];
static int g_current = K_TID_NONE;
static unsigned long g_next_seq;
static unsigned long g_next_join_seq;

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static int tid_ok(int tid) {
    return tid >= 0 && tid < K_MAX_THREADS;
}

static int lock_ok(int h) {
    return h >= 0 && h < K_MAX_LOCKS && g_locks[h].used;
}

static int cond_ok(int h) {
    return h >= 0 && h < K_MAX_CONDS && g_conds[h].used;
}

/* Make a blocked thread READY at the back of the READY queue.  A thread that
 * is already READY keeps its place (it was already waiting). */
static void thread_make_ready(int tid) {
    thread_slot *t = &g_threads[tid];
    if (t->state == K_READY) {
        return;
    }
    if (t->state != K_BLOCKED) {
        return;
    }
    t->state = K_READY;
    t->seq = g_next_seq++;
}

static int lock_queue_index(const lock_slot *l, int tid) {
    int i;
    for (i = 0; i < l->nwait; i++) {
        if (l->waiters[i] == tid) {
            return i;
        }
    }
    return -1;
}

static void lock_queue_remove(lock_slot *l, int tid) {
    int idx = lock_queue_index(l, tid);
    int i;
    if (idx < 0) {
        return;
    }
    for (i = idx; i + 1 < l->nwait; i++) {
        l->waiters[i] = l->waiters[i + 1];
    }
    l->nwait--;
}

static void lock_queue_push_back(lock_slot *l, int tid) {
    if (l->nwait < K_MAX_THREADS && lock_queue_index(l, tid) < 0) {
        l->waiters[l->nwait++] = tid;
    }
}

static void lock_queue_push_front(lock_slot *l, int tid) {
    int i;
    if (l->nwait >= K_MAX_THREADS || lock_queue_index(l, tid) >= 0) {
        return;
    }
    for (i = l->nwait; i > 0; i--) {
        l->waiters[i] = l->waiters[i - 1];
    }
    l->waiters[0] = tid;
    l->nwait++;
}

/* Hand a free lock to its longest-waiting queued thread, if any. */
static void lock_grant_front(lock_slot *l) {
    int w;
    if (l->owner != K_TID_NONE || l->nwait <= 0) {
        return;
    }
    w = l->waiters[0];
    lock_queue_remove(l, w);
    l->owner = w;
    thread_make_ready(w);
}

/* ------------------------------------------------------------------ */
/* kernel control                                                      */
/* ------------------------------------------------------------------ */

void k_init(void) {
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].state = K_UNUSED;
        g_threads[i].fn = 0;
        g_threads[i].arg = 0;
        g_threads[i].seq = 0;
        g_threads[i].pend = K_PEND_NONE;
        g_threads[i].pend_lock = K_HANDLE_NONE;
        g_threads[i].pend_cond = K_HANDLE_NONE;
        g_threads[i].pend_tid = K_TID_NONE;
        g_threads[i].join_done = 0;
        g_threads[i].join_seq = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].nwait = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].nwait = 0;
    }
    g_current = K_TID_NONE;
    g_next_seq = 0;
    g_next_join_seq = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int i;
    thread_slot *t;

    if (fn == 0) {
        return K_TID_NONE;
    }
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_UNUSED || g_threads[i].state == K_EXITED) {
            break;
        }
    }
    if (i == K_MAX_THREADS) {
        return K_TID_NONE;
    }

    t = &g_threads[i];
    t->state = K_READY;
    t->fn = fn;
    t->arg = arg;
    t->seq = g_next_seq++;
    t->pend = K_PEND_NONE;
    t->pend_lock = K_HANDLE_NONE;
    t->pend_cond = K_HANDLE_NONE;
    t->pend_tid = K_TID_NONE;
    t->join_done = 0;
    t->join_seq = 0;
    return i;
}

int k_state(int tid) {
    if (!tid_ok(tid)) {
        return K_UNUSED;
    }
    return g_threads[tid].state;
}

int k_current(void) {
    return g_current;
}

int k_run(int max_steps) {
    int executed = 0;

    if (max_steps < 0) {
        return -1;
    }
    while (executed < max_steps) {
        int pick = K_TID_NONE;
        int i;
        k_thread_fn fn;
        void *arg;

        for (i = 0; i < K_MAX_THREADS; i++) {
            if (g_threads[i].state != K_READY) {
                continue;
            }
            if (pick == K_TID_NONE ||
                g_threads[i].seq < g_threads[pick].seq ||
                (g_threads[i].seq == g_threads[pick].seq && i < pick)) {
                pick = i;
            }
        }
        if (pick == K_TID_NONE) {
            break;
        }

        fn = g_threads[pick].fn;
        arg = g_threads[pick].arg;
        g_current = pick;
        fn(arg);
        g_current = K_TID_NONE;
        executed++;

        /* A thread that simply returned goes to the back of the READY queue. */
        if (g_threads[pick].state == K_READY) {
            g_threads[pick].seq = g_next_seq++;
        }
    }
    return executed;
}

void k_yield(void) {
    /* The caller is re-queued at the back of the READY queue when its step
     * returns; a function invocation cannot be interrupted, so nothing else
     * is needed here. */
}

void k_exit(void) {
    int cur = g_current;
    int order[K_MAX_THREADS];
    int n = 0;
    int i, j;
    thread_slot *me;

    if (cur == K_TID_NONE) {
        return;
    }
    me = &g_threads[cur];
    me->state = K_EXITED;
    me->pend = K_PEND_NONE;

    /* Wake every thread blocked in k_join() on this thread, in the order the
     * joiners entered k_join(): waking order becomes READY-queue order, so it
     * must follow join order rather than table order. */
    for (i = 0; i < K_MAX_THREADS; i++) {
        thread_slot *t = &g_threads[i];
        if (t->state == K_BLOCKED && t->pend == K_PEND_JOIN &&
            t->pend_tid == cur) {
            j = n++;
            while (j > 0 && g_threads[order[j - 1]].join_seq > t->join_seq) {
                order[j] = order[j - 1];
                j--;
            }
            order[j] = i;
        }
    }
    for (i = 0; i < n; i++) {
        g_threads[order[i]].join_done = 1;
        thread_make_ready(order[i]);
    }
}

int k_join(int tid) {
    int cur = g_current;
    thread_slot *t;
    thread_slot *me;

    if (!tid_ok(tid)) {
        return -K_EINVAL;
    }
    t = &g_threads[tid];
    if (cur == K_TID_NONE) {
        /* Contract 14: outside a step no join can complete, not even a join
         * on an already-exited thread. */
        return -K_EINVAL;
    }
    if (tid == cur) {
        return -K_EINVAL;
    }
    me = &g_threads[cur];

    if (me->pend == K_PEND_JOIN && me->pend_tid == tid) {
        /* Retry of a join that blocked: the target has exited. */
        if (me->join_done || t->state == K_EXITED) {
            me->pend = K_PEND_NONE;
            me->join_done = 0;
            return 0;
        }
        me->state = K_BLOCKED;
        return K_PENDING;
    }

    if (t->state == K_UNUSED) {
        return -K_EINVAL;
    }
    if (t->state == K_EXITED) {
        return 0;
    }

    me->pend = K_PEND_JOIN;
    me->pend_tid = tid;
    me->join_done = 0;
    me->join_seq = g_next_join_seq++;
    me->state = K_BLOCKED;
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
            g_locks[i].nwait = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    int cur = g_current;
    lock_slot *l;
    thread_slot *me;

    if (!lock_ok(lock)) {
        return -K_EINVAL;
    }
    if (cur == K_TID_NONE) {
        return -K_EINVAL;
    }
    l = &g_locks[lock];
    me = &g_threads[cur];

    if (l->owner == cur) {
        /* Already owned (a granted retry, or a repeated acquire). */
        if (me->pend == K_PEND_LOCK && me->pend_lock == lock) {
            me->pend = K_PEND_NONE;
        }
        return 0;
    }

    if (l->owner == K_TID_NONE) {
        l->owner = cur;
        if (me->pend == K_PEND_LOCK && me->pend_lock == lock) {
            me->pend = K_PEND_NONE;
        }
        return 0;
    }

    /* Held by another thread: queue up in FIFO order. */
    if (!(me->pend == K_PEND_LOCK && me->pend_lock == lock)) {
        me->pend = K_PEND_LOCK;
        me->pend_lock = lock;
        lock_queue_push_back(l, cur);
    }
    me->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    int cur = g_current;
    lock_slot *l;

    if (!lock_ok(lock)) {
        return -K_EINVAL;
    }
    if (cur == K_TID_NONE) {
        return -K_EINVAL;  /* contract 14: release needs a step context */
    }
    l = &g_locks[lock];
    if (l->owner != cur) {
        return -K_EPERM;
    }

    l->owner = K_TID_NONE;
    /* Direct hand-off: the longest-waiting queued thread gets the lock. */
    if (l->nwait > 0) {
        int w = l->waiters[0];
        lock_queue_remove(l, w);
        l->owner = w;
        thread_make_ready(w);
    }
    return 0;
}

int k_lock_destroy(int lock) {
    if (!lock_ok(lock)) {
        return -K_EINVAL;
    }
    if (g_locks[lock].owner != K_TID_NONE || g_locks[lock].nwait > 0) {
        return -K_EBUSY;
    }
    g_locks[lock].used = 0;
    g_locks[lock].owner = K_TID_NONE;
    g_locks[lock].nwait = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_ok(lock)) {
        return K_TID_NONE;
    }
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
            g_conds[i].nwait = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    int cur = g_current;
    thread_slot *me;
    lock_slot *l;
    cond_slot *c;

    if (!lock_ok(lock)) {
        return -K_EINVAL;
    }
    if (cur == K_TID_NONE) {
        return -K_EINVAL;
    }
    me = &g_threads[cur];
    l = &g_locks[lock];

    if (me->pend == K_PEND_COND && me->pend_cond == cond &&
        me->pend_lock == lock) {
        /* Retry of a wait that was signalled.  A signalled waiter is only made
         * READY once it actually owns the lock, so normally the lock is here;
         * otherwise it stays queued and blocked.  A free lock is handed to the
         * FIFO front, never barged past earlier waiters. */
        if (l->owner == cur) {
            me->pend = K_PEND_NONE;
            return 0;
        }
        if (l->owner == K_TID_NONE) {
            if (lock_queue_index(l, cur) < 0) {
                lock_queue_push_back(l, cur);
            }
            lock_grant_front(l);
            if (l->owner == cur) {
                me->pend = K_PEND_NONE;
                return 0;
            }
        }
        me->state = K_BLOCKED;
        return K_PENDING;
    }

    if (!cond_ok(cond)) {
        return -K_EINVAL;
    }
    if (l->owner != cur) {
        return -K_EINVAL;  /* the waiter must own the lock */
    }

    /* Release the lock, handing it directly to a queued lock waiter. */
    l->owner = K_TID_NONE;
    if (l->nwait > 0) {
        int w = l->waiters[0];
        lock_queue_remove(l, w);
        l->owner = w;
        thread_make_ready(w);
    }

    c = &g_conds[cond];
    if (c->nwait < K_MAX_THREADS) {
        c->waiters[c->nwait++] = cur;
    }
    me->pend = K_PEND_COND;
    me->pend_cond = cond;
    me->pend_lock = lock;
    me->state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond) {
    cond_slot *c;
    int w;
    int lh;
    int i;

    if (!cond_ok(cond)) {
        return -K_EINVAL;
    }
    c = &g_conds[cond];
    if (c->nwait == 0) {
        return 0;  /* no waiter: nothing happens, nothing is remembered */
    }

    w = c->waiters[0];
    for (i = 0; i + 1 < c->nwait; i++) {
        c->waiters[i] = c->waiters[i + 1];
    }
    c->nwait--;

    lh = g_threads[w].pend_lock;
    if (lock_ok(lh)) {
        lock_slot *l = &g_locks[lh];
        /* The waiter goes to the front of its lock queue and stays BLOCKED
         * until it owns the lock; a free lock is handed over immediately and
         * only that hand-over makes it READY. */
        lock_queue_push_front(l, w);
        lock_grant_front(l);
    } else {
        /* The waiter's lock no longer exists: let it retry and report that. */
        g_threads[w].pend = K_PEND_NONE;
        thread_make_ready(w);
    }
    return 0;
}

int k_cond_broadcast(int cond) {
    cond_slot *c;
    int tmp[K_MAX_THREADS];
    int n;
    int i;

    if (!cond_ok(cond)) {
        return -K_EINVAL;
    }
    c = &g_conds[cond];
    n = c->nwait;
    if (n == 0) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        tmp[i] = c->waiters[i];
    }
    c->nwait = 0;

    /* Insert at the front of each waiter's lock queue, in reverse so that the
     * FIFO order of the condition waiters is preserved.  They stay BLOCKED
     * until they own their lock (contract 6.11). */
    for (i = n - 1; i >= 0; i--) {
        int w = tmp[i];
        int lh = g_threads[w].pend_lock;
        if (lock_ok(lh)) {
            lock_queue_push_front(&g_locks[lh], w);
        }
    }
    /* Only a waiter that actually receives a free lock becomes READY; the
     * rest remain BLOCKED in the queue, earliest waiter for a lock first. */
    for (i = 0; i < n; i++) {
        int w = tmp[i];
        int lh = g_threads[w].pend_lock;
        if (lock_ok(lh)) {
            lock_grant_front(&g_locks[lh]);
        } else {
            g_threads[w].pend = K_PEND_NONE;
            thread_make_ready(w);
        }
    }
    return 0;
}

int k_cond_destroy(int cond) {
    if (!cond_ok(cond)) {
        return -K_EINVAL;
    }
    if (g_conds[cond].nwait > 0) {
        return -K_EBUSY;
    }
    g_conds[cond].used = 0;
    g_conds[cond].nwait = 0;
    return 0;
}
