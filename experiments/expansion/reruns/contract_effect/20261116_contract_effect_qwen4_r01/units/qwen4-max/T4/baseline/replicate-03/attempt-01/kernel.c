#include "kernel.h"

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    int join_target;
} thread_t;

typedef struct {
    int used;
    int owner;
    int q[K_MAX_THREADS];
    int qn;
} lock_t;

typedef struct {
    int tid;
    int lock;
} cond_waiter_t;

typedef struct {
    int used;
    cond_waiter_t w[K_MAX_THREADS];
    int wn;
} cond_t;

static thread_t threads[K_MAX_THREADS];
static lock_t locks[K_MAX_LOCKS];
static cond_t conds[K_MAX_CONDS];

static int ready_q[K_MAX_THREADS];
static int ready_n;
static int cur_tid;
static int yielded;

static void ready_push(int tid) {
    ready_q[ready_n++] = tid;
}

static int ready_pop(void) {
    int tid = ready_q[0];
    for (int i = 1; i < ready_n; i++) ready_q[i - 1] = ready_q[i];
    ready_n--;
    return tid;
}

static void wake(int tid) {
    if (threads[tid].state == K_BLOCKED) {
        threads[tid].state = K_READY;
        ready_push(tid);
    }
}

static void wake_group(int *tids, int n) {
    for (int i = 1; i < n; i++) {
        int t = tids[i], j = i;
        while (j > 0 && tids[j - 1] > t) { tids[j] = tids[j - 1]; j--; }
        tids[j] = t;
    }
    for (int i = 0; i < n; i++) wake(tids[i]);
}

static void block_cur(void) {
    threads[cur_tid].state = K_BLOCKED;
}

static int lq_find(const lock_t *L, int tid) {
    for (int i = 0; i < L->qn; i++)
        if (L->q[i] == tid) return i;
    return -1;
}

static void lq_insert(lock_t *L, int pos, int tid) {
    for (int i = L->qn; i > pos; i--) L->q[i] = L->q[i - 1];
    L->q[pos] = tid;
    L->qn++;
}

static void lq_remove(lock_t *L, int tid) {
    int pos = lq_find(L, tid);
    if (pos < 0) return;
    for (int i = pos + 1; i < L->qn; i++) L->q[i - 1] = L->q[i];
    L->qn--;
}

static void lock_handoff(lock_t *L) {
    if (L->qn > 0) {
        int tid = L->q[0];
        lq_remove(L, tid);
        L->owner = tid;
        wake(tid);
    } else {
        L->owner = K_TID_NONE;
    }
}

static int lock_valid(int lock) {
    return lock >= 0 && lock < K_MAX_LOCKS && locks[lock].used;
}

static int cond_valid(int cond) {
    return cond >= 0 && cond < K_MAX_CONDS && conds[cond].used;
}

void k_init(void) {
    for (int i = 0; i < K_MAX_THREADS; i++) {
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].state = K_UNUSED;
        threads[i].join_target = K_TID_NONE;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].used = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].qn = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        conds[i].used = 0;
        conds[i].wn = 0;
    }
    ready_n = 0;
    cur_tid = K_TID_NONE;
    yielded = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    if (fn == NULL) return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].state = K_READY;
            threads[i].join_target = K_TID_NONE;
            ready_push(i);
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
    return cur_tid;
}

int k_run(int max_steps) {
    if (max_steps < 0) return -1;
    int steps = 0;
    while (steps < max_steps && ready_n > 0) {
        int tid = ready_pop();
        cur_tid = tid;
        yielded = 0;
        threads[tid].fn(threads[tid].arg);
        cur_tid = K_TID_NONE;
        if (threads[tid].state == K_READY && !yielded) ready_push(tid);
        steps++;
    }
    return steps;
}

void k_yield(void) {
    if (cur_tid == K_TID_NONE) return;
    ready_push(cur_tid);
    yielded = 1;
}

void k_exit(void) {
    if (cur_tid == K_TID_NONE) return;
    int me = cur_tid;
    threads[me].state = K_EXITED;
    int tids[K_MAX_THREADS], n = 0;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_BLOCKED && threads[i].join_target == me) {
            threads[i].join_target = K_TID_NONE;
            tids[n++] = i;
        }
    }
    wake_group(tids, n);
}

int k_join(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS || threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (cur_tid == K_TID_NONE || tid == cur_tid) return -K_EINVAL;
    if (threads[tid].state == K_EXITED) {
        threads[cur_tid].join_target = K_TID_NONE;
        return 0;
    }
    threads[cur_tid].join_target = tid;
    block_cur();
    return K_PENDING;
}

int k_lock_create(void) {
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].used) {
            locks[i].used = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    if (!lock_valid(lock)) return -K_EINVAL;
    if (cur_tid == K_TID_NONE) return -K_EINVAL;
    lock_t *L = &locks[lock];
    if (L->owner == cur_tid) return 0;
    int pos = lq_find(L, cur_tid);
    if (L->owner == K_TID_NONE && (L->qn == 0 || pos == 0)) {
        lq_remove(L, cur_tid);
        L->owner = cur_tid;
        return 0;
    }
    if (pos < 0) lq_insert(L, L->qn, cur_tid);
    block_cur();
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (!lock_valid(lock)) return -K_EINVAL;
    if (cur_tid == K_TID_NONE || locks[lock].owner != cur_tid) return -K_EPERM;
    lock_handoff(&locks[lock]);
    return 0;
}

int k_lock_destroy(int lock) {
    if (!lock_valid(lock)) return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].qn > 0) return -K_EBUSY;
    locks[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_valid(lock)) return K_TID_NONE;
    return locks[lock].owner;
}

int k_cond_create(void) {
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].used) {
            conds[i].used = 1;
            conds[i].wn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    if (!cond_valid(cond) || !lock_valid(lock)) return -K_EINVAL;
    if (cur_tid == K_TID_NONE) return -K_EINVAL;
    cond_t *C = &conds[cond];
    lock_t *L = &locks[lock];

    for (int i = 0; i < C->wn; i++) {
        if (C->w[i].tid == cur_tid) {
            block_cur();
            return K_PENDING;
        }
    }

    int pos = lq_find(L, cur_tid);
    if (pos >= 0) {
        if (L->owner == K_TID_NONE && pos == 0) {
            lq_remove(L, cur_tid);
            L->owner = cur_tid;
            return 0;
        }
        block_cur();
        return K_PENDING;
    }

    if (L->owner != cur_tid) return -K_EINVAL;
    lock_handoff(L);
    C->w[C->wn].tid = cur_tid;
    C->w[C->wn].lock = lock;
    C->wn++;
    block_cur();
    return K_PENDING;
}

int k_cond_signal(int cond) {
    if (!cond_valid(cond)) return 0;
    cond_t *C = &conds[cond];
    if (C->wn == 0) return 0;
    cond_waiter_t e = C->w[0];
    for (int i = 1; i < C->wn; i++) C->w[i - 1] = C->w[i];
    C->wn--;
    if (lock_valid(e.lock)) lq_insert(&locks[e.lock], 0, e.tid);
    wake(e.tid);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (!cond_valid(cond)) return 0;
    cond_t *C = &conds[cond];
    int off[K_MAX_LOCKS] = {0};
    int tids[K_MAX_THREADS], n = 0;
    for (int i = 0; i < C->wn; i++) {
        cond_waiter_t e = C->w[i];
        if (lock_valid(e.lock)) lq_insert(&locks[e.lock], off[e.lock]++, e.tid);
        tids[n++] = e.tid;
    }
    C->wn = 0;
    wake_group(tids, n);
    return 0;
}

int k_cond_destroy(int cond) {
    if (!cond_valid(cond)) return -K_EINVAL;
    if (conds[cond].wn > 0) return -K_EBUSY;
    conds[cond].used = 0;
    return 0;
}