#include "kernel.h"

#define B_NONE 0
#define B_LOCK 1
#define B_COND 2
#define B_COND_SIGNALLED 3
#define B_JOIN 4

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    int kind;
    int wait_lock;
    int wait_cond;
    int join_target;
} k_thread;

typedef struct {
    int used;
    int owner;
    int q[K_MAX_THREADS];
    int n;
} k_lock;

typedef struct {
    int used;
    int q[K_MAX_THREADS];
    int n;
} k_cond;

static k_thread threads[K_MAX_THREADS];
static k_lock locks[K_MAX_LOCKS];
static k_cond conds[K_MAX_CONDS];

static int ready_q[K_MAX_THREADS];
static int ready_n;
static int current_tid;

static void ready_push(int tid) {
    ready_q[ready_n++] = tid;
}

static int ready_pop(void) {
    int tid = ready_q[0];
    for (int i = 1; i < ready_n; i++) ready_q[i - 1] = ready_q[i];
    ready_n--;
    return tid;
}

static void make_ready(int tid) {
    threads[tid].state = K_READY;
    ready_push(tid);
}

static void lockq_insert_front(k_lock *l, int tid) {
    for (int i = l->n; i > 0; i--) l->q[i] = l->q[i - 1];
    l->q[0] = tid;
    l->n++;
}

static void lockq_push_back(k_lock *l, int tid) {
    l->q[l->n++] = tid;
}

static int lockq_pop_front(k_lock *l) {
    int tid = l->q[0];
    for (int i = 1; i < l->n; i++) l->q[i - 1] = l->q[i];
    l->n--;
    return tid;
}

static void lockq_remove(k_lock *l, int tid) {
    for (int i = 0; i < l->n; i++) {
        if (l->q[i] == tid) {
            for (int j = i + 1; j < l->n; j++) l->q[j - 1] = l->q[j];
            l->n--;
            return;
        }
    }
}

static int condq_pop_front(k_cond *c) {
    int tid = c->q[0];
    for (int i = 1; i < c->n; i++) c->q[i - 1] = c->q[i];
    c->n--;
    return tid;
}

static int valid_lock(int h) {
    return h >= 0 && h < K_MAX_LOCKS && locks[h].used;
}

static int valid_cond(int h) {
    return h >= 0 && h < K_MAX_CONDS && conds[h].used;
}

/* Hand a free lock to its longest-waiting queued thread, if any. */
static void lock_handoff(int h) {
    k_lock *l = &locks[h];
    if (l->owner != K_TID_NONE || l->n == 0) return;
    int tid = lockq_pop_front(l);
    l->owner = tid;
    if (threads[tid].kind == B_LOCK) {
        threads[tid].kind = B_NONE;
        threads[tid].wait_lock = -1;
    }
    make_ready(tid);
}

void k_init(void) {
    for (int i = 0; i < K_MAX_THREADS; i++) {
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].state = K_UNUSED;
        threads[i].kind = B_NONE;
        threads[i].wait_lock = -1;
        threads[i].wait_cond = -1;
        threads[i].join_target = K_TID_NONE;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].used = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].n = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        conds[i].used = 0;
        conds[i].n = 0;
    }
    ready_n = 0;
    current_tid = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg) {
    if (fn == NULL) return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].kind = B_NONE;
            threads[i].wait_lock = -1;
            threads[i].wait_cond = -1;
            threads[i].join_target = K_TID_NONE;
            make_ready(i);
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
    int executed = 0;
    while (executed < max_steps && ready_n > 0) {
        int tid = ready_pop();
        current_tid = tid;
        threads[tid].fn(threads[tid].arg);
        if (threads[tid].state == K_READY) ready_push(tid);
        current_tid = K_TID_NONE;
        executed++;
    }
    return executed;
}

void k_yield(void) {
    /* Returning from the step already sends the caller to the back of the
     * READY queue; nothing extra to do here. */
}

void k_exit(void) {
    if (current_tid == K_TID_NONE) return;
    int me = current_tid;
    threads[me].state = K_EXITED;
    threads[me].kind = B_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_BLOCKED && threads[i].kind == B_JOIN &&
            threads[i].join_target == me) {
            threads[i].kind = B_NONE;
            threads[i].join_target = K_TID_NONE;
            make_ready(i);
        }
    }
}

int k_join(int tid) {
    if (current_tid == K_TID_NONE) return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS || threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (tid == current_tid) return -K_EINVAL;
    if (threads[tid].state == K_EXITED) {
        threads[current_tid].kind = B_NONE;
        return 0;
    }
    threads[current_tid].kind = B_JOIN;
    threads[current_tid].join_target = tid;
    threads[current_tid].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void) {
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].used) {
            locks[i].used = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    if (!valid_lock(lock) || current_tid == K_TID_NONE) return -K_EINVAL;
    k_lock *l = &locks[lock];
    k_thread *t = &threads[current_tid];
    if (l->owner == current_tid) {
        lockq_remove(l, current_tid);
        t->kind = B_NONE;
        t->wait_lock = -1;
        return 0;
    }
    if (l->owner == K_TID_NONE) {
        l->owner = current_tid;
        t->kind = B_NONE;
        t->wait_lock = -1;
        return 0;
    }
    if (!(t->kind == B_LOCK && t->wait_lock == lock)) {
        lockq_push_back(l, current_tid);
        t->kind = B_LOCK;
        t->wait_lock = lock;
    }
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (!valid_lock(lock)) return -K_EINVAL;
    if (current_tid == K_TID_NONE || locks[lock].owner != current_tid)
        return -K_EPERM;
    locks[lock].owner = K_TID_NONE;
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (!valid_lock(lock)) return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].n > 0) return -K_EBUSY;
    locks[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!valid_lock(lock)) return K_TID_NONE;
    return locks[lock].owner;
}

int k_cond_create(void) {
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].used) {
            conds[i].used = 1;
            conds[i].n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    if (!valid_cond(cond) || !valid_lock(lock) || current_tid == K_TID_NONE)
        return -K_EINVAL;
    k_thread *t = &threads[current_tid];
    if (t->kind == B_COND_SIGNALLED && t->wait_cond == cond &&
        t->wait_lock == lock) {
        if (locks[lock].owner == current_tid) {
            lockq_remove(&locks[lock], current_tid);
            t->kind = B_NONE;
            t->wait_cond = -1;
            t->wait_lock = -1;
            return 0;
        }
        /* Signalled but the lock has not been released yet: stay queued. */
        t->state = K_BLOCKED;
        return K_PENDING;
    }
    if (locks[lock].owner != current_tid) return -K_EINVAL;
    locks[lock].owner = K_TID_NONE;
    lock_handoff(lock);
    conds[cond].q[conds[cond].n++] = current_tid;
    t->kind = B_COND;
    t->wait_cond = cond;
    t->wait_lock = lock;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond) {
    if (!valid_cond(cond) || conds[cond].n == 0) return 0;
    int tid = condq_pop_front(&conds[cond]);
    k_thread *t = &threads[tid];
    int lock = t->wait_lock;
    lockq_insert_front(&locks[lock], tid);
    t->kind = B_COND_SIGNALLED;
    make_ready(tid);
    lock_handoff(lock);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (!valid_cond(cond) || conds[cond].n == 0) return 0;
    k_cond *c = &conds[cond];
    int lock = threads[c->q[0]].wait_lock;
    /* Insert from the tail so the waiters keep FIFO order at the front. */
    for (int i = c->n - 1; i >= 0; i--) {
        int tid = c->q[i];
        lockq_insert_front(&locks[lock], tid);
        threads[tid].kind = B_COND_SIGNALLED;
        make_ready(tid);
    }
    c->n = 0;
    lock_handoff(lock);
    return 0;
}

int k_cond_destroy(int cond) {
    if (!valid_cond(cond)) return -K_EINVAL;
    if (conds[cond].n > 0) return -K_EBUSY;
    conds[cond].used = 0;
    return 0;
}