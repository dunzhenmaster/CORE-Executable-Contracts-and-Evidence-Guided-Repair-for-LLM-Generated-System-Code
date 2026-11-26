#include "kernel.h"

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
    int ready_seq;
    int yielded;
    int join_target;
    int join_seq;
    int cond_pending;
    int wait_lock;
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
static int seq_counter;
static int current_tid;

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
    threads[tid].ready_seq = ++seq_counter;
    threads[tid].yielded = 0;
}

static void q_insert(int *q, int *count, int pos, int tid) {
    for (int i = *count; i > pos; i--) q[i] = q[i - 1];
    q[pos] = tid;
    (*count)++;
}

static int q_pop_front(int *q, int *count) {
    int tid = q[0];
    for (int i = 1; i < *count; i++) q[i - 1] = q[i];
    (*count)--;
    return tid;
}

static int q_contains(const int *q, int count, int tid) {
    for (int i = 0; i < count; i++) if (q[i] == tid) return 1;
    return 0;
}

/* Hand ownership to the longest-waiting queued thread, or clear the owner. */
static void lock_handoff(int h) {
    lock_t *l = &locks[h];
    if (l->qcount > 0) {
        int t = q_pop_front(l->queue, &l->qcount);
        l->owner = t;
        make_ready(t);
    } else {
        l->owner = K_TID_NONE;
    }
}

void k_init(void) {
    for (int i = 0; i < K_MAX_THREADS; i++) {
        threads[i].state = K_UNUSED;
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].ready_seq = 0;
        threads[i].yielded = 0;
        threads[i].join_target = K_TID_NONE;
        threads[i].join_seq = 0;
        threads[i].cond_pending = 0;
        threads[i].wait_lock = K_HANDLE_NONE;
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
    seq_counter = 0;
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
            threads[i].cond_pending = 0;
            threads[i].wait_lock = K_HANDLE_NONE;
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
        threads[best].yielded = 0;
        threads[best].fn(threads[best].arg);

        if (threads[best].state == K_READY && !threads[best].yielded) {
            make_ready(best);
        }
        current_tid = K_TID_NONE;
        steps++;
    }
    return steps;
}

void k_yield(void) {
    if (current_tid == K_TID_NONE) return;
    make_ready(current_tid);
    threads[current_tid].yielded = 1;
}

void k_exit(void) {
    if (current_tid == K_TID_NONE) return;
    int me = current_tid;
    threads[me].state = K_EXITED;

    /* Wake joiners in the order they entered k_join. */
    for (;;) {
        int best = K_TID_NONE;
        for (int i = 0; i < K_MAX_THREADS; i++) {
            if (threads[i].state != K_BLOCKED) continue;
            if (threads[i].join_target != me) continue;
            if (best == K_TID_NONE || threads[i].join_seq < threads[best].join_seq) {
                best = i;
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
    threads[current_tid].join_seq = ++seq_counter;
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
    lock_t *l = &locks[lock];
    if (l->owner == current_tid) return 0;
    if (l->owner == K_TID_NONE) {
        l->owner = current_tid;
        return 0;
    }
    if (!q_contains(l->queue, l->qcount, current_tid)) {
        q_insert(l->queue, &l->qcount, l->qcount, current_tid);
    }
    threads[current_tid].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (!valid_lock(lock) || current_tid == K_TID_NONE) return -K_EINVAL;
    lock_t *l = &locks[lock];
    if (l->owner != current_tid) return -K_EPERM;
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (!valid_lock(lock)) return -K_EINVAL;
    lock_t *l = &locks[lock];
    if (l->owner != K_TID_NONE || l->qcount > 0) return -K_EBUSY;
    l->used = 0;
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
    if (locks[lock].owner != me) return -K_EINVAL;

    if (threads[me].cond_pending) {
        /* Retry after wakeup: the lock has been reacquired. */
        threads[me].cond_pending = 0;
        threads[me].wait_lock = K_HANDLE_NONE;
        return 0;
    }

    cond_t *c = &conds[cond];
    if (!q_contains(c->queue, c->qcount, me)) {
        q_insert(c->queue, &c->qcount, c->qcount, me);
    }
    threads[me].cond_pending = 1;
    threads[me].wait_lock = lock;
    lock_handoff(lock);
    threads[me].state = K_BLOCKED;
    return K_PENDING;
}

/* Move the first n cond waiters (FIFO) to the front of their locks' queues,
 * preserving their relative order; hand each free lock to its new head only. */
static void cond_wake(int cond, int n) {
    cond_t *c = &conds[cond];
    if (n > c->qcount) n = c->qcount;
    if (n == 0) return;

    int moved_lock[K_MAX_THREADS];
    int nmoved = 0;
    int touched[K_MAX_LOCKS];
    int ntouched = 0;

    for (int k = 0; k < n; k++) {
        int t = c->queue[k];
        int h = threads[t].wait_lock;
        int offset = 0;
        for (int j = 0; j < nmoved; j++) {
            if (moved_lock[j] == h) offset++;
        }
        q_insert(locks[h].queue, &locks[h].qcount, offset, t);
        moved_lock[nmoved] = h;
        nmoved++;
        int seen = 0;
        for (int j = 0; j < ntouched; j++) if (touched[j] == h) seen = 1;
        if (!seen) touched[ntouched++] = h;
    }
    for (int k = n; k < c->qcount; k++) c->queue[k - n] = c->queue[k];
    c->qcount -= n;

    for (int j = 0; j < ntouched; j++) {
        int h = touched[j];
        if (locks[h].owner == K_TID_NONE && locks[h].qcount > 0) {
            int t = q_pop_front(locks[h].queue, &locks[h].qcount);
            locks[h].owner = t;
            make_ready(t);
        }
    }
}

int k_cond_signal(int cond) {
    if (!valid_cond(cond)) return -K_EINVAL;
    cond_wake(cond, 1);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (!valid_cond(cond)) return -K_EINVAL;
    cond_wake(cond, conds[cond].qcount);
    return 0;
}

int k_cond_destroy(int cond) {
    if (!valid_cond(cond)) return -K_EINVAL;
    if (conds[cond].qcount > 0) return -K_EBUSY;
    conds[cond].used = 0;
    return 0;
}