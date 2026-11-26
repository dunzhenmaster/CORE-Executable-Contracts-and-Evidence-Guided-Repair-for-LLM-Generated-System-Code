#include "kernel.h"

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
    unsigned long ready_tick;
    int join_target;
    int wc_active;
    int wc_cond;
    int wc_lock;
} thread_t;

typedef struct {
    int used;
    int owner;
    int q[K_MAX_THREADS];
    int nq;
} lock_t;

typedef struct {
    int used;
    int w[K_MAX_THREADS];
    int nw;
} cond_t;

static thread_t threads[K_MAX_THREADS];
static lock_t locks[K_MAX_LOCKS];
static cond_t conds[K_MAX_CONDS];
static unsigned long clock_tick;
static int current_tid;

void k_init(void) {
    for (int i = 0; i < K_MAX_THREADS; i++) {
        threads[i].state = K_UNUSED;
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].ready_tick = 0;
        threads[i].join_target = K_TID_NONE;
        threads[i].wc_active = 0;
        threads[i].wc_cond = K_HANDLE_NONE;
        threads[i].wc_lock = K_HANDLE_NONE;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].used = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].nq = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        conds[i].used = 0;
        conds[i].nw = 0;
    }
    clock_tick = 0;
    current_tid = K_TID_NONE;
}

static int valid_tid(int tid) {
    return tid >= 0 && tid < K_MAX_THREADS && threads[tid].state != K_UNUSED;
}

static int valid_lock(int h) {
    return h >= 0 && h < K_MAX_LOCKS && locks[h].used;
}

static int valid_cond(int h) {
    return h >= 0 && h < K_MAX_CONDS && conds[h].used;
}

static void wake(int tid) {
    threads[tid].state = K_READY;
    threads[tid].ready_tick = ++clock_tick;
}

static void block_current(void) {
    threads[current_tid].state = K_BLOCKED;
}

int k_spawn(k_thread_fn fn, void *arg) {
    if (fn == NULL) return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].join_target = K_TID_NONE;
            threads[i].wc_active = 0;
            wake(i);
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
    while (executed < max_steps) {
        int best = K_TID_NONE;
        for (int i = 0; i < K_MAX_THREADS; i++) {
            if (threads[i].state != K_READY) continue;
            if (best == K_TID_NONE ||
                threads[i].ready_tick < threads[best].ready_tick ||
                (threads[i].ready_tick == threads[best].ready_tick && i < best)) {
                best = i;
            }
        }
        if (best == K_TID_NONE) break;
        current_tid = best;
        threads[best].fn(threads[best].arg);
        current_tid = K_TID_NONE;
        if (threads[best].state == K_READY) {
            threads[best].ready_tick = ++clock_tick;
        }
        executed++;
    }
    return executed;
}

void k_yield(void) {
    if (current_tid != K_TID_NONE && threads[current_tid].state == K_READY) {
        threads[current_tid].ready_tick = ++clock_tick;
    }
}

void k_exit(void) {
    if (current_tid == K_TID_NONE) return;
    int me = current_tid;
    threads[me].state = K_EXITED;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_BLOCKED && threads[i].join_target == me) {
            threads[i].join_target = K_TID_NONE;
            wake(i);
        }
    }
}

int k_join(int tid) {
    if (!valid_tid(tid) || current_tid == K_TID_NONE || tid == current_tid) {
        return -K_EINVAL;
    }
    if (threads[tid].state == K_EXITED) return 0;
    threads[current_tid].join_target = tid;
    block_current();
    return K_PENDING;
}

int k_lock_create(void) {
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].used) {
            locks[i].used = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].nq = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

static void lock_queue_push_back(int h, int tid) {
    locks[h].q[locks[h].nq++] = tid;
}

static void lock_queue_push_front(int h, int tid) {
    for (int i = locks[h].nq; i > 0; i--) {
        locks[h].q[i] = locks[h].q[i - 1];
    }
    locks[h].q[0] = tid;
    locks[h].nq++;
}

static int lock_queue_pop_front(int h) {
    int tid = locks[h].q[0];
    for (int i = 1; i < locks[h].nq; i++) {
        locks[h].q[i - 1] = locks[h].q[i];
    }
    locks[h].nq--;
    return tid;
}

static int lock_queue_contains(int h, int tid) {
    for (int i = 0; i < locks[h].nq; i++) {
        if (locks[h].q[i] == tid) return 1;
    }
    return 0;
}

int k_lock_acquire(int lock) {
    if (!valid_lock(lock) || current_tid == K_TID_NONE) return -K_EINVAL;
    int me = current_tid;
    if (locks[lock].owner == me) return 0;
    if (locks[lock].owner == K_TID_NONE && locks[lock].nq == 0) {
        locks[lock].owner = me;
        return 0;
    }
    if (!lock_queue_contains(lock, me)) {
        lock_queue_push_back(lock, me);
    }
    block_current();
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (!valid_lock(lock)) return -K_EINVAL;
    if (current_tid == K_TID_NONE || locks[lock].owner != current_tid) {
        return -K_EPERM;
    }
    if (locks[lock].nq > 0) {
        int next = lock_queue_pop_front(lock);
        locks[lock].owner = next;
        wake(next);
    } else {
        locks[lock].owner = K_TID_NONE;
    }
    return 0;
}

int k_lock_destroy(int lock) {
    if (!valid_lock(lock)) return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].nq > 0) return -K_EBUSY;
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
            conds[i].nw = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

static void cond_remove_waiter(int cond, int pos) {
    for (int i = pos + 1; i < conds[cond].nw; i++) {
        conds[cond].w[i - 1] = conds[cond].w[i];
    }
    conds[cond].nw--;
}

int k_cond_wait(int cond, int lock) {
    if (!valid_cond(cond) || !valid_lock(lock) || current_tid == K_TID_NONE) {
        return -K_EINVAL;
    }
    int me = current_tid;
    thread_t *t = &threads[me];
    if (t->wc_active && t->wc_cond == cond && t->wc_lock == lock) {
        if (locks[lock].owner == me) {
            t->wc_active = 0;
            return 0;
        }
        if (!lock_queue_contains(lock, me)) {
            lock_queue_push_front(lock, me);
        }
        block_current();
        return K_PENDING;
    }
    if (locks[lock].owner != me) return -K_EINVAL;
    (void)k_lock_release(lock);
    conds[cond].w[conds[cond].nw++] = me;
    t->wc_active = 1;
    t->wc_cond = cond;
    t->wc_lock = lock;
    block_current();
    return K_PENDING;
}

int k_cond_signal(int cond) {
    if (!valid_cond(cond) || conds[cond].nw == 0) return 0;
    int tid = conds[cond].w[0];
    cond_remove_waiter(cond, 0);
    int lock = threads[tid].wc_lock;
    lock_queue_push_front(lock, tid);
    wake(tid);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (!valid_cond(cond)) return 0;
    for (int i = conds[cond].nw - 1; i >= 0; i--) {
        int tid = conds[cond].w[i];
        int lock = threads[tid].wc_lock;
        lock_queue_push_front(lock, tid);
        wake(tid);
    }
    conds[cond].nw = 0;
    return 0;
}

int k_cond_destroy(int cond) {
    if (!valid_cond(cond)) return -K_EINVAL;
    if (conds[cond].nw > 0) return -K_EBUSY;
    conds[cond].used = 0;
    return 0;
}