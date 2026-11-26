#include "kernel.h"

#define CW_NONE 0
#define CW_COND 1
#define CW_LOCK 2
#define CW_DONE 3

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
    unsigned long ready_seq;
    int join_target;
    unsigned long join_seq;
    int cw_phase;
    int cw_cond;
    int cw_lock;
} thread_t;

typedef struct {
    int used;
    int owner;
    int queue[K_MAX_THREADS];
    int qcount;
} lock_t;

typedef struct {
    int used;
    int queue[K_MAX_THREADS];
    int qcount;
} cond_t;

static thread_t threads[K_MAX_THREADS];
static lock_t locks[K_MAX_LOCKS];
static cond_t conds[K_MAX_CONDS];
static unsigned long seq;
static int current_tid = K_TID_NONE;

static int valid_tid(int tid) {
    return tid >= 0 && tid < K_MAX_THREADS;
}

static int valid_lock(int h) {
    return h >= 0 && h < K_MAX_LOCKS && locks[h].used;
}

static int valid_cond(int h) {
    return h >= 0 && h < K_MAX_CONDS && conds[h].used;
}

static void make_ready(int tid) {
    threads[tid].state = K_READY;
    threads[tid].ready_seq = ++seq;
}

static void queue_insert(int *q, int *n, int pos, int tid) {
    for (int i = *n; i > pos; i--) q[i] = q[i - 1];
    q[pos] = tid;
    (*n)++;
}

static int queue_pop_front(int *q, int *n) {
    int tid = q[0];
    for (int i = 1; i < *n; i++) q[i - 1] = q[i];
    (*n)--;
    return tid;
}

static int queue_contains(const int *q, int n, int tid) {
    for (int i = 0; i < n; i++) if (q[i] == tid) return 1;
    return 0;
}

/* Hand ownership to the front waiter, if any; otherwise mark the lock free. */
static void lock_handoff(int h) {
    lock_t *L = &locks[h];
    if (L->qcount > 0) {
        int w = queue_pop_front(L->queue, &L->qcount);
        L->owner = w;
        if (threads[w].cw_phase == CW_LOCK) threads[w].cw_phase = CW_DONE;
        make_ready(w);
    } else {
        L->owner = K_TID_NONE;
    }
}

void k_init(void) {
    for (int i = 0; i < K_MAX_THREADS; i++) {
        threads[i].state = K_UNUSED;
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].ready_seq = 0;
        threads[i].join_target = K_TID_NONE;
        threads[i].join_seq = 0;
        threads[i].cw_phase = CW_NONE;
        threads[i].cw_cond = K_HANDLE_NONE;
        threads[i].cw_lock = K_HANDLE_NONE;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].used = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].qcount = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        conds[i].used = 0;
        conds[i].qcount = 0;
    }
    seq = 0;
    current_tid = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg) {
    if (fn == NULL) return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].join_target = K_TID_NONE;
            threads[i].join_seq = 0;
            threads[i].cw_phase = CW_NONE;
            threads[i].cw_cond = K_HANDLE_NONE;
            threads[i].cw_lock = K_HANDLE_NONE;
            make_ready(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (!valid_tid(tid)) return K_UNUSED;
    return threads[tid].state;
}

int k_current(void) {
    return current_tid;
}

int k_run(int max_steps) {
    if (max_steps < 0) return -1;
    int steps = 0;
    while (steps < max_steps) {
        int best = K_TID_NONE;
        for (int i = 0; i < K_MAX_THREADS; i++) {
            if (threads[i].state != K_READY) continue;
            if (best == K_TID_NONE ||
                threads[i].ready_seq < threads[best].ready_seq ||
                (threads[i].ready_seq == threads[best].ready_seq && i < best)) {
                best = i;
            }
        }
        if (best == K_TID_NONE) break;
        current_tid = best;
        threads[best].fn(threads[best].arg);
        if (threads[best].state == K_READY) {
            threads[best].ready_seq = ++seq;
        }
        current_tid = K_TID_NONE;
        steps++;
    }
    return steps;
}

void k_yield(void) {
    if (current_tid == K_TID_NONE) return;
    threads[current_tid].ready_seq = ++seq;
}

void k_exit(void) {
    if (current_tid == K_TID_NONE) return;
    int me = current_tid;
    threads[me].state = K_EXITED;
    /* Wake joiners in the order they entered k_join. */
    for (;;) {
        int best = K_TID_NONE;
        for (int i = 0; i < K_MAX_THREADS; i++) {
            if (threads[i].state == K_BLOCKED && threads[i].join_target == me) {
                if (best == K_TID_NONE || threads[i].join_seq < threads[best].join_seq) {
                    best = i;
                }
            }
        }
        if (best == K_TID_NONE) break;
        threads[best].join_target = K_TID_NONE;
        make_ready(best);
    }
}

int k_join(int tid) {
    if (current_tid == K_TID_NONE) return -K_EINVAL;
    if (!valid_tid(tid) || threads[tid].state == K_UNUSED) return -K_EINVAL;
    if (tid == current_tid) return -K_EINVAL;
    if (threads[tid].state == K_EXITED) return 0;
    threads[current_tid].join_target = tid;
    threads[current_tid].join_seq = ++seq;
    threads[current_tid].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void) {
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].used) {
            locks[i].used = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].qcount = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    if (!valid_lock(lock) || current_tid == K_TID_NONE) return -K_EINVAL;
    lock_t *L = &locks[lock];
    int me = current_tid;
    if (L->owner == me) return 0;
    if (L->owner == K_TID_NONE && L->qcount == 0) {
        L->owner = me;
        return 0;
    }
    if (!queue_contains(L->queue, L->qcount, me)) {
        queue_insert(L->queue, &L->qcount, L->qcount, me);
    }
    threads[me].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (!valid_lock(lock)) return -K_EINVAL;
    if (current_tid == K_TID_NONE) return -K_EINVAL;
    lock_t *L = &locks[lock];
    if (L->owner != current_tid) return -K_EPERM;
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (!valid_lock(lock)) return -K_EINVAL;
    lock_t *L = &locks[lock];
    if (L->owner != K_TID_NONE || L->qcount > 0) return -K_EBUSY;
    L->used = 0;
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
            conds[i].qcount = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    if (!valid_cond(cond) || !valid_lock(lock) || current_tid == K_TID_NONE) {
        return -K_EINVAL;
    }
    int me = current_tid;
    thread_t *T = &threads[me];
    if (T->cw_phase == CW_DONE) {
        T->cw_phase = CW_NONE;
        T->cw_cond = K_HANDLE_NONE;
        T->cw_lock = K_HANDLE_NONE;
        return 0;
    }
    if (locks[lock].owner != me) return -K_EINVAL;
    if (T->cw_phase == CW_NONE) {
        conds[cond].queue[conds[cond].qcount++] = me;
        T->cw_phase = CW_COND;
        T->cw_cond = cond;
        T->cw_lock = lock;
        lock_handoff(lock);
    }
    T->state = K_BLOCKED;
    return K_PENDING;
}

/* Move one cond waiter to the front region of its lock queue at `pos`. */
static void cond_move_waiter(int w, int pos) {
    thread_t *T = &threads[w];
    int h = T->cw_lock;
    T->cw_phase = CW_LOCK;
    queue_insert(locks[h].queue, &locks[h].qcount, pos, w);
}

int k_cond_signal(int cond) {
    if (!valid_cond(cond)) return -K_EINVAL;
    cond_t *C = &conds[cond];
    if (C->qcount == 0) return 0;
    int w = queue_pop_front(C->queue, &C->qcount);
    int h = threads[w].cw_lock;
    cond_move_waiter(w, 0);
    if (locks[h].owner == K_TID_NONE) lock_handoff(h);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (!valid_cond(cond)) return -K_EINVAL;
    cond_t *C = &conds[cond];
    if (C->qcount == 0) return 0;
    int waiters[K_MAX_THREADS];
    int n = C->qcount;
    for (int i = 0; i < n; i++) waiters[i] = C->queue[i];
    C->qcount = 0;
    unsigned long touched = 0;
    for (int i = 0; i < n; i++) {
        int w = waiters[i];
        int h = threads[w].cw_lock;
        int pos = 0;
        for (int j = 0; j < i; j++) {
            if (threads[waiters[j]].cw_lock == h) pos++;
        }
        cond_move_waiter(w, pos);
        touched |= 1UL << h;
    }
    for (int h = 0; h < K_MAX_LOCKS; h++) {
        if ((touched & (1UL << h)) && locks[h].owner == K_TID_NONE) {
            lock_handoff(h);
        }
    }
    return 0;
}

int k_cond_destroy(int cond) {
    if (!valid_cond(cond)) return -K_EINVAL;
    if (conds[cond].qcount > 0) return -K_EBUSY;
    conds[cond].used = 0;
    return 0;
}