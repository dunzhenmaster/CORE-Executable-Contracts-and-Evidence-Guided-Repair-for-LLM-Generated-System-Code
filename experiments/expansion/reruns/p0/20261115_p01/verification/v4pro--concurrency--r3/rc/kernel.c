#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * There is no real concurrency: the host drives execution with k_run().
 * One step invokes one READY thread's function once. All bookkeeping lives
 * in fixed tables and statics owned by this module; the system allocator,
 * threads and signals are never used.
 */

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;            /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    unsigned long age;    /* monotonic stamp of when it last became READY */
    int blk_kind;         /* 0 none, 1 lock, 2 cond, 3 join */
    int blk_obj;          /* lock handle (kinds 1,2) / cond handle (2) / tid (3) */
    int wait_lock;        /* kind 2: the lock k_cond_wait released */
    int cw_woken;         /* kind 2 waiter was signalled; must reacquire wait_lock */
    int join_satisfied;   /* tid whose exit already satisfied a pending join */
    unsigned long join_seq; /* monotonic stamp of when it entered k_join */
} thread_t;

typedef struct {
    int used;
    int owner;            /* tid, or K_TID_NONE */
    int q[K_MAX_THREADS];
    int q_head;
    int q_count;
} lock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];
    int q_head;
    int q_count;
} cond_t;

static thread_t threads[K_MAX_THREADS];
static lock_t locks[K_MAX_LOCKS];
static cond_t conds[K_MAX_CONDS];

static int current = K_TID_NONE;
static unsigned long ready_clock;
static unsigned long join_clock;

/* ---------------- small circular FIFO helpers ---------------- */

static void q_push_tail(int *q, int *head, int *count, int tid) {
    q[(*head + *count) % K_MAX_THREADS] = tid;
    (*count)++;
}

static void q_push_front(int *q, int *head, int *count, int tid) {
    *head = (*head + K_MAX_THREADS - 1) % K_MAX_THREADS;
    q[*head] = tid;
    (*count)++;
}

static int q_pop_front(int *q, int *head, int *count) {
    int tid = q[*head];
    *head = (*head + 1) % K_MAX_THREADS;
    (*count)--;
    return tid;
}

static void q_remove(int *q, int *head, int *count, int tid) {
    int tmp[K_MAX_THREADS];
    int n = 0;
    while (*count > 0) {
        int t = q_pop_front(q, head, count);
        if (t != tid) tmp[n++] = t;
    }
    for (int i = 0; i < n; i++) q_push_tail(q, head, count, tmp[i]);
}

/* ---------------- state transitions ---------------- */

static void make_ready(int tid) {
    if (threads[tid].state == K_BLOCKED) {
        threads[tid].state = K_READY;
        threads[tid].age = ++ready_clock;
    }
}

/*
 * Hand ownership of `lock` to its longest-waiting queued thread, if any.
 * A woken thread cannot be overtaken by a merely-READY thread: ownership
 * transfers directly at release time.
 */
static void lock_handoff(int lock) {
    lock_t *l = &locks[lock];
    if (l->q_count == 0) {
        l->owner = K_TID_NONE;
        return;
    }
    int next = q_pop_front(l->q, &l->q_head, &l->q_count);
    l->owner = next;
    thread_t *t = &threads[next];
    if (t->blk_kind == 1 && t->blk_obj == lock) t->blk_kind = 0;
    make_ready(next);
}

/* ---------------- public API ---------------- */

void k_init(void) {
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        threads[i].fn = 0;
        threads[i].arg = NULL;
        threads[i].state = K_UNUSED;
        threads[i].age = 0;
        threads[i].blk_kind = 0;
        threads[i].blk_obj = K_HANDLE_NONE;
        threads[i].wait_lock = K_HANDLE_NONE;
        threads[i].cw_woken = 0;
        threads[i].join_satisfied = K_TID_NONE;
        threads[i].join_seq = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].used = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].q_head = 0;
        locks[i].q_count = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        conds[i].used = 0;
        conds[i].q_head = 0;
        conds[i].q_count = 0;
    }
    current = K_TID_NONE;
    ready_clock = 0;
    join_clock = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int i;
    if (fn == NULL) return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].state = K_READY;
            threads[i].age = ++ready_clock;
            threads[i].blk_kind = 0;
            threads[i].blk_obj = K_HANDLE_NONE;
            threads[i].wait_lock = K_HANDLE_NONE;
            threads[i].cw_woken = 0;
            threads[i].join_satisfied = K_TID_NONE;
            threads[i].join_seq = 0;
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
    return current;
}

int k_run(int max_steps) {
    int steps = 0;
    int i;
    if (max_steps < 0) return -1;
    while (steps < max_steps) {
        int best = K_TID_NONE;
        for (i = 0; i < K_MAX_THREADS; i++) {
            if (threads[i].state != K_READY) continue;
            if (best == K_TID_NONE ||
                threads[i].age < threads[best].age ||
                (threads[i].age == threads[best].age && i < best))
                best = i;
        }
        if (best == K_TID_NONE) break;
        {
            k_thread_fn fn = threads[best].fn;
            void *arg = threads[best].arg;
            current = best;
            fn(arg);
            current = K_TID_NONE;
        }
        if (threads[best].state == K_READY) {
            /* it returned (or yielded): back of the READY queue */
            threads[best].age = ++ready_clock;
        }
        steps++;
    }
    return steps;
}

void k_yield(void) {
    if (current != K_TID_NONE && threads[current].state == K_READY) {
        threads[current].age = ++ready_clock;
    }
}

void k_exit(void) {
    int me, i, t;
    if (current == K_TID_NONE) return; /* outside a step: no effect */
    me = current;
    /* release every lock we own, handing each to its longest waiter */
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (locks[i].used && locks[i].owner == me) lock_handoff(i);
    }
    /* defensively drop ourselves from any wait queue */
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (locks[i].used)
            q_remove(locks[i].q, &locks[i].q_head, &locks[i].q_count, me);
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (conds[i].used)
            q_remove(conds[i].q, &conds[i].q_head, &conds[i].q_count, me);
    }
    /* wake every thread joining us, in the order they entered k_join */
    for (;;) {
        int best = K_TID_NONE;
        for (t = 0; t < K_MAX_THREADS; t++) {
            if (t == me || threads[t].state != K_BLOCKED) continue;
            if (threads[t].blk_kind != 3 || threads[t].blk_obj != me) continue;
            if (best == K_TID_NONE ||
                threads[t].join_seq < threads[best].join_seq)
                best = t;
        }
        if (best == K_TID_NONE) break;
        threads[best].blk_kind = 0;
        threads[best].join_satisfied = me;
        make_ready(best);
    }
    threads[me].state = K_EXITED;
    threads[me].blk_kind = 0;
    threads[me].cw_woken = 0;
}

int k_join(int tid) {
    thread_t *me;
    thread_t *t;
    if (current == K_TID_NONE) return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS) return -K_EINVAL;
    if (tid == current) return -K_EINVAL;
    me = &threads[current];
    t = &threads[tid];
    if (t->state == K_UNUSED) return -K_EINVAL;
    if (me->state == K_EXITED) return -K_EINVAL;
    if (me->join_satisfied == tid) {
        me->join_satisfied = K_TID_NONE;
        return 0;
    }
    if (t->state == K_EXITED) return 0;
    if (me->state == K_BLOCKED) return K_PENDING; /* already blocked this step */
    me->state = K_BLOCKED;
    me->blk_kind = 3;
    me->blk_obj = tid;
    me->join_seq = ++join_clock;
    return K_PENDING;
}

int k_lock_create(void) {
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].used) {
            locks[i].used = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].q_head = 0;
            locks[i].q_count = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    thread_t *me;
    if (current == K_TID_NONE) return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used) return -K_EINVAL;
    me = &threads[current];
    if (me->state == K_EXITED) return -K_EINVAL;
    if (me->state == K_BLOCKED) return K_PENDING; /* already blocked this step */
    if (locks[lock].owner == current) return 0;   /* we (still) own it */
    if (locks[lock].owner == K_TID_NONE) {
        locks[lock].owner = current;
        return 0;
    }
    /* finishing a signalled cond_wait: we are already at the front of this
     * lock's queue; just block again instead of enqueueing twice. */
    if (me->cw_woken && me->blk_kind == 2 && me->wait_lock == lock) {
        me->state = K_BLOCKED;
        return K_PENDING;
    }
    q_push_tail(locks[lock].q, &locks[lock].q_head, &locks[lock].q_count, current);
    me->state = K_BLOCKED;
    me->blk_kind = 1;
    me->blk_obj = lock;
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used) return -K_EINVAL;
    if (current == K_TID_NONE) return -K_EINVAL; /* outside a step */
    if (locks[lock].owner == K_TID_NONE) return -K_EPERM;
    if (locks[lock].owner != current) return -K_EPERM;
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    int t;
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used) return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].q_count > 0) return -K_EBUSY;
    for (t = 0; t < K_MAX_THREADS; t++) {
        int s = threads[t].state;
        if (s == K_UNUSED || s == K_EXITED) continue;
        if (threads[t].blk_kind == 2 && threads[t].wait_lock == lock)
            return -K_EBUSY; /* a cond waiter still references this lock */
    }
    locks[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used) return K_TID_NONE;
    return locks[lock].owner;
}

int k_cond_create(void) {
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].used) {
            conds[i].used = 1;
            conds[i].q_head = 0;
            conds[i].q_count = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    thread_t *me;
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].used) return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !locks[lock].used) return -K_EINVAL;
    if (current == K_TID_NONE) return -K_EINVAL; /* outside a step */
    me = &threads[current];
    if (me->state == K_EXITED) return -K_EINVAL;

    /* retry after a signal: the wait completes once the lock is ours again */
    if (me->cw_woken && me->blk_kind == 2 &&
        me->blk_obj == cond && me->wait_lock == lock) {
        if (locks[lock].owner == current) {
            me->cw_woken = 0;
            me->blk_kind = 0;
            me->blk_obj = K_HANDLE_NONE;
            me->wait_lock = K_HANDLE_NONE;
            return 0;
        }
        /* still queued for the lock: stay blocked until it is handed over */
        me->state = K_BLOCKED;
        return K_PENDING;
    }

    if (me->state == K_BLOCKED) return K_PENDING; /* already blocked this step */
    if (locks[lock].owner != current) return -K_EINVAL; /* caller must hold it */

    /* first wait: join the condition's FIFO queue, then release the lock
     * (handing it to the lock's longest-waiting queued thread, if any) */
    q_push_tail(conds[cond].q, &conds[cond].q_head, &conds[cond].q_count, current);
    me->state = K_BLOCKED;
    me->blk_kind = 2;
    me->blk_obj = cond;
    me->wait_lock = lock;
    me->cw_woken = 0;
    lock_handoff(lock);
    return K_PENDING;
}

int k_cond_signal(int cond) {
    cond_t *c;
    int tid, lock;
    thread_t *t;
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].used) return -K_EINVAL;
    c = &conds[cond];
    if (c->q_count == 0) return 0;
    tid = q_pop_front(c->q, &c->q_head, &c->q_count);
    t = &threads[tid];
    lock = t->wait_lock;
    /* move the waiter to the front of its lock's FIFO queue; it stays
     * K_BLOCKED until the lock is handed to it */
    q_push_front(locks[lock].q, &locks[lock].q_head, &locks[lock].q_count, tid);
    t->cw_woken = 1;
    if (locks[lock].owner == K_TID_NONE) lock_handoff(lock);
    return 0;
}

int k_cond_broadcast(int cond) {
    cond_t *c;
    int waiters[K_MAX_THREADS];
    int n = 0, i;
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].used) return -K_EINVAL;
    c = &conds[cond];
    while (c->q_count > 0) {
        waiters[n++] = q_pop_front(c->q, &c->q_head, &c->q_count);
    }
    /* insert at the front of each waiter's lock queue; iterate in reverse so
     * that within one lock the oldest waiter still ends up first. The waiters
     * remain K_BLOCKED until the lock is handed to them. */
    for (i = n - 1; i >= 0; i--) {
        int tid = waiters[i];
        int lock = threads[tid].wait_lock;
        q_push_front(locks[lock].q, &locks[lock].q_head, &locks[lock].q_count, tid);
        threads[tid].cw_woken = 1;
    }
    /* a free lock is handed to its queue head only; the rest keep waiting */
    for (i = 0; i < n; i++) {
        int lock = threads[waiters[i]].wait_lock;
        if (locks[lock].owner == K_TID_NONE) lock_handoff(lock);
    }
    return 0;
}

int k_cond_destroy(int cond) {
    int t;
    if (cond < 0 || cond >= K_MAX_CONDS || !conds[cond].used) return -K_EINVAL;
    if (conds[cond].q_count > 0) return -K_EBUSY;
    for (t = 0; t < K_MAX_THREADS; t++) {
        int s = threads[t].state;
        if (s == K_UNUSED || s == K_EXITED) continue;
        if (threads[t].blk_kind == 2 && threads[t].blk_obj == cond)
            return -K_EBUSY; /* a waiter has not finished with it yet */
    }
    conds[cond].used = 0;
    return 0;
}
