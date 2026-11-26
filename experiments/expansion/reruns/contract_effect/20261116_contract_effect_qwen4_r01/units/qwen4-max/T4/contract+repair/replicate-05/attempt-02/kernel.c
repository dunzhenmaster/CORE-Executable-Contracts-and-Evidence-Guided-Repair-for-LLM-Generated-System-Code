#include "kernel.h"

#define QCAP (K_MAX_THREADS + 1)

typedef struct {
    int data[QCAP];
    int head;
    int count;
} queue;

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
    unsigned long ready_at;
    int join_target;
    unsigned long join_seq;
    int wait_lock;
    int cond_moved;
} thread;

typedef struct {
    int used;
    int owner;
    queue q;
} lock;

typedef struct {
    int used;
    queue q;
} cond;

static thread threads[K_MAX_THREADS];
static lock locks[K_MAX_LOCKS];
static cond conds[K_MAX_CONDS];
static unsigned long clock_seq;
static unsigned long join_counter;
static int current_tid;
static int stepping;

static void q_init(queue *q) {
    q->head = 0;
    q->count = 0;
}

static int q_empty(const queue *q) {
    return q->count == 0;
}

static int q_contains(const queue *q, int tid) {
    for (int i = 0; i < q->count; i++) {
        if (q->data[(q->head + i) % QCAP] == tid) return 1;
    }
    return 0;
}

static void q_push_back(queue *q, int tid) {
    q->data[(q->head + q->count) % QCAP] = tid;
    q->count++;
}

static void q_push_front(queue *q, int tid) {
    q->head = (q->head + QCAP - 1) % QCAP;
    q->data[q->head] = tid;
    q->count++;
}

static int q_pop_front(queue *q) {
    int tid = q->data[q->head];
    q->head = (q->head + 1) % QCAP;
    q->count--;
    return tid;
}

static void q_remove(queue *q, int tid) {
    int idx = -1;
    for (int i = 0; i < q->count; i++) {
        if (q->data[(q->head + i) % QCAP] == tid) { idx = i; break; }
    }
    if (idx < 0) return;
    for (int i = idx; i < q->count - 1; i++) {
        q->data[(q->head + i) % QCAP] = q->data[(q->head + i + 1) % QCAP];
    }
    q->count--;
}

static void q_push_front_block(queue *q, const int *tids, int n) {
    for (int i = n - 1; i >= 0; i--) q_push_front(q, tids[i]);
}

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
    threads[tid].ready_at = ++clock_seq;
}

static void grant_lock(int h, int tid) {
    locks[h].owner = tid;
    make_ready(tid);
}

static void release_owned(int h) {
    lock *L = &locks[h];
    if (!q_empty(&L->q)) {
        grant_lock(h, q_pop_front(&L->q));
    } else {
        L->owner = K_TID_NONE;
    }
}

void k_init(void) {
    for (int i = 0; i < K_MAX_THREADS; i++) {
        threads[i].state = K_UNUSED;
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].ready_at = 0;
        threads[i].join_target = K_TID_NONE;
        threads[i].join_seq = 0;
        threads[i].wait_lock = K_HANDLE_NONE;
        threads[i].cond_moved = 0;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].used = 0;
        locks[i].owner = K_TID_NONE;
        q_init(&locks[i].q);
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        conds[i].used = 0;
        q_init(&conds[i].q);
    }
    clock_seq = 0;
    join_counter = 0;
    current_tid = K_TID_NONE;
    stepping = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    if (fn == NULL) return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].join_target = K_TID_NONE;
            threads[i].join_seq = 0;
            threads[i].wait_lock = K_HANDLE_NONE;
            threads[i].cond_moved = 0;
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
        int best = -1;
        for (int i = 0; i < K_MAX_THREADS; i++) {
            if (threads[i].state != K_READY) continue;
            if (best < 0 || threads[i].ready_at < threads[best].ready_at) best = i;
        }
        if (best < 0) break;
        current_tid = best;
        stepping = 1;
        threads[best].fn(threads[best].arg);
        stepping = 0;
        current_tid = K_TID_NONE;
        if (threads[best].state == K_READY) make_ready(best);
        steps++;
    }
    return steps;
}

void k_yield(void) {
    if (!stepping) return;
    make_ready(current_tid);
}

void k_exit(void) {
    if (!stepping) return;
    int tid = current_tid;
    threads[tid].state = K_EXITED;
    for (int h = 0; h < K_MAX_LOCKS; h++) {
        if (locks[h].used && locks[h].owner == tid) release_owned(h);
    }
    for (;;) {
        int best = -1;
        for (int i = 0; i < K_MAX_THREADS; i++) {
            if (threads[i].state != K_BLOCKED || threads[i].join_target != tid) continue;
            if (best < 0 || threads[i].join_seq < threads[best].join_seq) best = i;
        }
        if (best < 0) break;
        threads[best].join_target = K_TID_NONE;
        make_ready(best);
    }
}

int k_join(int tid) {
    if (!stepping) return -K_EINVAL;
    if (!valid_tid(tid) || tid == current_tid) return -K_EINVAL;
    if (threads[tid].state == K_UNUSED) return -K_EINVAL;
    if (threads[tid].state == K_EXITED) return 0;
    if (threads[current_tid].state == K_BLOCKED &&
        threads[current_tid].join_target == tid) {
        return K_PENDING;
    }
    threads[current_tid].join_target = tid;
    threads[current_tid].join_seq = ++join_counter;
    threads[current_tid].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void) {
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].used) {
            locks[i].used = 1;
            locks[i].owner = K_TID_NONE;
            q_init(&locks[i].q);
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int h) {
    if (!stepping || !valid_lock(h)) return -K_EINVAL;
    lock *L = &locks[h];
    int tid = current_tid;
    if (L->owner == K_TID_NONE) {
        grant_lock(h, tid);
        return 0;
    }
    if (L->owner == tid) return 0;
    if (!q_contains(&L->q, tid)) q_push_back(&L->q, tid);
    threads[tid].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int h) {
    if (!stepping) return -K_EINVAL;
    if (!valid_lock(h)) return -K_EINVAL;
    if (locks[h].owner != current_tid) return -K_EPERM;
    release_owned(h);
    return 0;
}

int k_lock_destroy(int h) {
    if (!valid_lock(h)) return -K_EINVAL;
    if (locks[h].owner != K_TID_NONE || !q_empty(&locks[h].q)) return -K_EBUSY;
    locks[h].used = 0;
    return 0;
}

int k_lock_owner(int h) {
    if (!valid_lock(h)) return K_TID_NONE;
    return locks[h].owner;
}

int k_cond_create(void) {
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].used) {
            conds[i].used = 1;
            q_init(&conds[i].q);
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int c, int h) {
    if (!stepping || !valid_cond(c) || !valid_lock(h)) return -K_EINVAL;
    if (locks[h].owner != current_tid) return -K_EINVAL;
    int tid = current_tid;
    if (threads[tid].cond_moved) {
        threads[tid].cond_moved = 0;
        if (locks[h].owner == tid) return 0;
        if (locks[h].owner == K_TID_NONE) {
            q_remove(&locks[h].q, tid);
            grant_lock(h, tid);
            return 0;
        }
        if (!q_contains(&locks[h].q, tid)) q_push_back(&locks[h].q, tid);
        threads[tid].state = K_BLOCKED;
        return K_PENDING;
    }
    threads[tid].wait_lock = h;
    if (!q_contains(&conds[c].q, tid)) q_push_back(&conds[c].q, tid);
    release_owned(h);
    threads[tid].state = K_BLOCKED;
    return K_PENDING;
}

static void move_waiter_to_lock(int c, int h, int tid) {
    q_remove(&conds[c].q, tid);
    threads[tid].cond_moved = 1;
    q_push_front(&locks[h].q, tid);
}

int k_cond_signal(int c) {
    if (!valid_cond(c)) return -K_EINVAL;
    cond *C = &conds[c];
    if (q_empty(&C->q)) return 0;
    int tid = C->q.data[C->q.head];
    int h = threads[tid].wait_lock;
    if (!valid_lock(h)) return 0;
    move_waiter_to_lock(c, h, tid);
    if (locks[h].owner == K_TID_NONE) grant_lock(h, q_pop_front(&locks[h].q));
    return 0;
}

int k_cond_broadcast(int c) {
    if (!valid_cond(c)) return -K_EINVAL;
    cond *C = &conds[c];
    if (q_empty(&C->q)) return 0;
    int h = threads[C->q.data[C->q.head]].wait_lock;
    if (!valid_lock(h)) return 0;
    int batch[QCAP];
    int n = 0;
    while (!q_empty(&C->q)) batch[n++] = q_pop_front(&C->q);
    for (int i = 0; i < n; i++) threads[batch[i]].cond_moved = 1;
    q_push_front_block(&locks[h].q, batch, n);
    if (locks[h].owner == K_TID_NONE) grant_lock(h, q_pop_front(&locks[h].q));
    return 0;
}

int k_cond_destroy(int c) {
    if (!valid_cond(c)) return -K_EINVAL;
    if (!q_empty(&conds[c].q)) return -K_EBUSY;
    conds[c].used = 0;
    return 0;
}