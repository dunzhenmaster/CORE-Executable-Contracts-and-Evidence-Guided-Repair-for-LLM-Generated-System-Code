#include "kernel.h"

#define WAIT_NONE 0
#define WAIT_LOCK 1
#define WAIT_COND 2
#define WAIT_JOIN 3

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
    int wait_kind;
    int wait_lock;
    int wait_cond;
    int join_target;
    int cv_woken;
    unsigned long wait_seq;
} thread_t;

typedef struct {
    int in_use;
    int owner;
    int q[K_MAX_THREADS];
    int qn;
} lock_t;

typedef struct {
    int in_use;
    int q[K_MAX_THREADS];
    int qn;
} cond_t;

static thread_t threads[K_MAX_THREADS];
static lock_t locks[K_MAX_LOCKS];
static cond_t conds[K_MAX_CONDS];

static int ready_q[K_MAX_THREADS];
static int ready_n;
static int current_tid;
static int in_step;
static int yielded;
static unsigned long wait_clock;

static void rq_push(int tid) {
    ready_q[ready_n++] = tid;
}

static int rq_pop(void) {
    int tid = ready_q[0];
    for (int i = 1; i < ready_n; i++) ready_q[i - 1] = ready_q[i];
    ready_n--;
    return tid;
}

static void rq_remove(int tid) {
    for (int i = 0; i < ready_n; i++) {
        if (ready_q[i] == tid) {
            for (int j = i + 1; j < ready_n; j++) ready_q[j - 1] = ready_q[j];
            ready_n--;
            return;
        }
    }
}

static int lq_has(const lock_t *l, int tid) {
    for (int i = 0; i < l->qn; i++)
        if (l->q[i] == tid) return 1;
    return 0;
}

static void lq_push_back(lock_t *l, int tid) {
    l->q[l->qn++] = tid;
}

static void lq_push_front(lock_t *l, int tid) {
    for (int i = l->qn; i > 0; i--) l->q[i] = l->q[i - 1];
    l->q[0] = tid;
    l->qn++;
}

static int lq_pop_front(lock_t *l) {
    int tid = l->q[0];
    for (int i = 1; i < l->qn; i++) l->q[i - 1] = l->q[i];
    l->qn--;
    return tid;
}

static int cq_pop_front(cond_t *c) {
    int tid = c->q[0];
    for (int i = 1; i < c->qn; i++) c->q[i - 1] = c->q[i];
    c->qn--;
    return tid;
}

static void block_current(int kind, int lock, int cond, int target) {
    thread_t *t = &threads[current_tid];
    rq_remove(current_tid);
    t->state = K_BLOCKED;
    t->wait_kind = kind;
    t->wait_lock = lock;
    t->wait_cond = cond;
    t->join_target = target;
    t->wait_seq = ++wait_clock;
}

static void make_ready(int tid) {
    threads[tid].state = K_READY;
    rq_push(tid);
}

static int lock_valid(int h) {
    return h >= 0 && h < K_MAX_LOCKS && locks[h].in_use;
}

static int cond_valid(int h) {
    return h >= 0 && h < K_MAX_CONDS && conds[h].in_use;
}

static int tid_valid(int tid) {
    return tid >= 0 && tid < K_MAX_THREADS;
}

static void lock_handoff(lock_t *l) {
    if (l->qn > 0) {
        int tid = lq_pop_front(l);
        l->owner = tid;
        make_ready(tid);
    } else {
        l->owner = K_TID_NONE;
    }
}

static int acquire_retry(int h) {
    thread_t *t = &threads[current_tid];
    lock_t *l = &locks[h];
    if (l->owner == current_tid) {
        t->wait_kind = WAIT_NONE;
        t->cv_woken = 0;
        return 0;
    }
    return K_PENDING;
}

void k_init(void) {
    for (int i = 0; i < K_MAX_THREADS; i++) {
        threads[i].state = K_UNUSED;
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].wait_kind = WAIT_NONE;
        threads[i].wait_lock = -1;
        threads[i].wait_cond = -1;
        threads[i].join_target = -1;
        threads[i].cv_woken = 0;
        threads[i].wait_seq = 0;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].in_use = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].qn = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        conds[i].in_use = 0;
        conds[i].qn = 0;
    }
    ready_n = 0;
    current_tid = K_TID_NONE;
    in_step = 0;
    yielded = 0;
    wait_clock = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    if (fn == NULL) return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i].state = K_READY;
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].wait_kind = WAIT_NONE;
            threads[i].wait_lock = -1;
            threads[i].wait_cond = -1;
            threads[i].join_target = -1;
            threads[i].cv_woken = 0;
            threads[i].wait_seq = 0;
            rq_push(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (!tid_valid(tid)) return K_UNUSED;
    return threads[tid].state;
}

int k_current(void) {
    return in_step ? current_tid : K_TID_NONE;
}

int k_run(int max_steps) {
    if (max_steps < 0) return -1;
    int steps = 0;
    while (steps < max_steps && ready_n > 0) {
        int tid = rq_pop();
        current_tid = tid;
        in_step = 1;
        yielded = 0;
        threads[tid].fn(threads[tid].arg);
        in_step = 0;
        current_tid = K_TID_NONE;
        if (threads[tid].state == K_READY && !yielded) rq_push(tid);
        steps++;
    }
    return steps;
}

void k_yield(void) {
    if (!in_step) return;
    if (threads[current_tid].state != K_READY) return;
    rq_remove(current_tid);
    rq_push(current_tid);
    yielded = 1;
}

void k_exit(void) {
    if (!in_step) return;
    int me = current_tid;
    threads[me].state = K_EXITED;
    threads[me].wait_kind = WAIT_NONE;
    rq_remove(me);
    /* Wake joiners in the order they entered k_join, not in tid order. */
    for (;;) {
        int best = -1;
        for (int i = 0; i < K_MAX_THREADS; i++) {
            if (threads[i].state == K_BLOCKED &&
                threads[i].wait_kind == WAIT_JOIN &&
                threads[i].join_target == me &&
                (best < 0 || threads[i].wait_seq < threads[best].wait_seq))
                best = i;
        }
        if (best < 0) break;
        threads[best].wait_kind = WAIT_NONE;
        make_ready(best);
    }
}

int k_join(int tid) {
    if (!in_step) return -K_EINVAL;
    if (!tid_valid(tid) || tid == current_tid) return -K_EINVAL;
    if (threads[tid].state == K_UNUSED) return -K_EINVAL;
    if (threads[tid].state == K_EXITED) return 0;
    if (threads[current_tid].wait_kind == WAIT_JOIN &&
        threads[current_tid].join_target == tid)
        return K_PENDING;
    block_current(WAIT_JOIN, -1, -1, tid);
    return K_PENDING;
}

int k_lock_create(void) {
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].in_use) {
            locks[i].in_use = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    if (!in_step || !lock_valid(lock)) return -K_EINVAL;
    lock_t *l = &locks[lock];
    thread_t *t = &threads[current_tid];
    if (l->owner == current_tid) {
        /* Retry by the owner (including a cond-woken thread re-running its
         * acquire before the pending cond_wait completes): never queue self. */
        if (t->wait_kind == WAIT_LOCK && t->wait_lock == lock) {
            t->wait_kind = WAIT_NONE;
            t->cv_woken = 0;
        }
        return 0;
    }
    if (t->wait_kind == WAIT_LOCK && t->wait_lock == lock)
        return acquire_retry(lock);
    if (l->owner == K_TID_NONE && l->qn == 0) {
        l->owner = current_tid;
        return 0;
    }
    if (!lq_has(l, current_tid)) lq_push_back(l, current_tid);
    block_current(WAIT_LOCK, lock, -1, -1);
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (!in_step || !lock_valid(lock)) return -K_EINVAL;
    lock_t *l = &locks[lock];
    if (l->owner != current_tid) return -K_EPERM;
    lock_handoff(l);
    return 0;
}

int k_lock_destroy(int lock) {
    if (!lock_valid(lock)) return -K_EINVAL;
    lock_t *l = &locks[lock];
    if (l->owner != K_TID_NONE || l->qn > 0) return -K_EBUSY;
    l->in_use = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_valid(lock)) return K_TID_NONE;
    return locks[lock].owner;
}

int k_cond_create(void) {
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].in_use) {
            conds[i].in_use = 1;
            conds[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    if (!in_step || !cond_valid(cond) || !lock_valid(lock)) return -K_EINVAL;
    if (locks[lock].owner != current_tid) return -K_EINVAL;
    thread_t *t = &threads[current_tid];
    cond_t *c = &conds[cond];
    if (t->wait_kind == WAIT_COND && t->wait_cond == cond && t->cv_woken)
        return acquire_retry(lock);
    c->q[c->qn++] = current_tid;
    t->cv_woken = 0;
    lock_handoff(&locks[lock]);
    block_current(WAIT_COND, lock, cond, -1);
    return K_PENDING;
}

static void cond_move_one(cond_t *c, lock_t *l) {
    int tid = cq_pop_front(c);
    threads[tid].cv_woken = 1;
    lq_push_front(l, tid);
    if (l->owner == K_TID_NONE) {
        l->owner = lq_pop_front(l);
        make_ready(l->owner);
    }
}

int k_cond_signal(int cond) {
    if (!cond_valid(cond)) return -K_EINVAL;
    cond_t *c = &conds[cond];
    if (c->qn == 0) return 0;
    int lock = threads[c->q[0]].wait_lock;
    cond_move_one(c, &locks[lock]);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (!cond_valid(cond)) return -K_EINVAL;
    cond_t *c = &conds[cond];
    if (c->qn == 0) return 0;
    int lock = threads[c->q[0]].wait_lock;
    lock_t *l = &locks[lock];
    /* Reverse insertion keeps the waiters' FIFO order at the queue front. */
    while (c->qn > 0) {
        int tid = c->q[c->qn - 1];
        c->qn--;
        threads[tid].cv_woken = 1;
        lq_push_front(l, tid);
    }
    if (l->owner == K_TID_NONE) {
        l->owner = lq_pop_front(l);
        make_ready(l->owner);
    }
    return 0;
}

int k_cond_destroy(int cond) {
    if (!cond_valid(cond)) return -K_EINVAL;
    if (conds[cond].qn > 0) return -K_EBUSY;
    conds[cond].in_use = 0;
    return 0;
}