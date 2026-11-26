#include "kernel.h"

typedef struct {
    int used;
    int state;
    k_thread_fn fn;
    void *arg;
    unsigned long seq;
    int requeued;
    int in_condq;
    int wait_cond;
    int wait_lock;
} thread_t;

typedef struct {
    int used;
    int owner;
    int q[K_MAX_THREADS];
    int n;
} lock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];
    int n;
} cond_t;

static thread_t threads[K_MAX_THREADS];
static lock_t locks[K_MAX_LOCKS];
static cond_t conds[K_MAX_CONDS];
static int joinq[K_MAX_THREADS][K_MAX_THREADS];
static int joinn[K_MAX_THREADS];

static int current;
static int in_step;
static unsigned long next_seq;

static int valid_tid(int tid) {
    return tid >= 0 && tid < K_MAX_THREADS;
}

static int valid_lock(int h) {
    return h >= 0 && h < K_MAX_LOCKS && locks[h].used;
}

static int valid_cond(int h) {
    return h >= 0 && h < K_MAX_CONDS && conds[h].used;
}

static void q_push(int *q, int *n, int tid) {
    q[(*n)++] = tid;
}

static void q_remove(int *q, int *n, int tid) {
    int i, j;
    for (i = 0; i < *n; i++) {
        if (q[i] == tid) {
            for (j = i; j < *n - 1; j++) q[j] = q[j + 1];
            (*n)--;
            return;
        }
    }
}

static int q_has(const int *q, int n, int tid) {
    int i;
    for (i = 0; i < n; i++) if (q[i] == tid) return 1;
    return 0;
}

static void q_push_front(int *q, int *n, int tid) {
    int i;
    for (i = *n; i > 0; i--) q[i] = q[i - 1];
    q[0] = tid;
    (*n)++;
}

static void make_ready(int tid) {
    threads[tid].state = K_READY;
    threads[tid].seq = next_seq++;
    threads[tid].requeued = 1;
}

/* A free lock with waiters goes to the front waiter, never to a barging thread. */
static void grant_if_free(int h) {
    lock_t *L = &locks[h];
    if (L->owner == K_TID_NONE && L->n > 0) {
        int t = L->q[0];
        q_remove(L->q, &L->n, t);
        L->owner = t;
        make_ready(t);
    }
}

static void release_owned(int h) {
    lock_t *L = &locks[h];
    if (L->n > 0) {
        int t = L->q[0];
        q_remove(L->q, &L->n, t);
        L->owner = t;
        make_ready(t);
    } else {
        L->owner = K_TID_NONE;
    }
}

void k_init(void) {
    int i, j;
    for (i = 0; i < K_MAX_THREADS; i++) {
        threads[i].used = 0;
        threads[i].state = K_UNUSED;
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].seq = 0;
        threads[i].requeued = 0;
        threads[i].in_condq = 0;
        threads[i].wait_cond = -1;
        threads[i].wait_lock = -1;
        joinn[i] = 0;
        for (j = 0; j < K_MAX_THREADS; j++) joinq[i][j] = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].used = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].n = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        conds[i].used = 0;
        conds[i].n = 0;
    }
    current = K_TID_NONE;
    in_step = 0;
    next_seq = 1;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int i;
    if (fn == NULL) return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i].used = 1;
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].in_condq = 0;
            threads[i].wait_cond = -1;
            threads[i].wait_lock = -1;
            joinn[i] = 0;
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
    return current;
}

void k_yield(void) {
    if (!in_step) return;
    make_ready(current);
}

void k_exit(void) {
    int i, n;
    if (!in_step) return;
    threads[current].state = K_EXITED;
    n = joinn[current];
    for (i = 0; i < n; i++) make_ready(joinq[current][i]);
    joinn[current] = 0;
}

int k_join(int tid) {
    if (!in_step) return -K_EINVAL;
    if (!valid_tid(tid) || tid == current) return -K_EINVAL;
    if (threads[tid].state == K_UNUSED) return -K_EINVAL;
    if (threads[tid].state == K_EXITED) return 0;
    if (!q_has(joinq[tid], joinn[tid], current))
        q_push(joinq[tid], &joinn[tid], current);
    threads[current].state = K_BLOCKED;
    return K_PENDING;
}

int k_run(int max_steps) {
    int steps = 0;
    if (max_steps < 0) return -1;
    while (steps < max_steps) {
        int best = -1, i;
        for (i = 0; i < K_MAX_THREADS; i++) {
            if (threads[i].state != K_READY) continue;
            if (best < 0 || threads[i].seq < threads[best].seq ||
                (threads[i].seq == threads[best].seq && i < best))
                best = i;
        }
        if (best < 0) break;
        current = best;
        in_step = 1;
        threads[best].requeued = 0;
        threads[best].fn(threads[best].arg);
        in_step = 0;
        current = K_TID_NONE;
        if (threads[best].state == K_READY && !threads[best].requeued)
            make_ready(best);
        steps++;
    }
    return steps;
}

int k_lock_create(void) {
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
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
    lock_t *L;
    if (!in_step || !valid_lock(lock)) return -K_EINVAL;
    L = &locks[lock];
    if (L->owner == current) return 0;
    if (L->owner == K_TID_NONE) {
        L->owner = current;
        return 0;
    }
    if (!q_has(L->q, L->n, current)) q_push(L->q, &L->n, current);
    threads[current].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    lock_t *L;
    if (!in_step || !valid_lock(lock)) return -K_EINVAL;
    L = &locks[lock];
    if (L->owner != current) return -K_EPERM;
    release_owned(lock);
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
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].used) {
            conds[i].used = 1;
            conds[i].n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    cond_t *C;
    lock_t *L;
    if (!in_step || !valid_cond(cond) || !valid_lock(lock)) return -K_EINVAL;
    if (locks[lock].owner != current) return -K_EINVAL;
    C = &conds[cond];
    L = &locks[lock];
    if (!threads[current].in_condq) {
        q_push(C->q, &C->n, current);
        threads[current].in_condq = 1;
        threads[current].wait_cond = cond;
        threads[current].wait_lock = lock;
        release_owned(lock);
        threads[current].state = K_BLOCKED;
        return K_PENDING;
    }
    if (q_has(C->q, C->n, current)) {
        threads[current].state = K_BLOCKED;
        return K_PENDING;
    }
    /* Signalled: the wait completes only once the lock is held again. */
    if (L->owner == current || L->owner == K_TID_NONE) {
        L->owner = current;
        threads[current].in_condq = 0;
        threads[current].wait_cond = -1;
        threads[current].wait_lock = -1;
        return 0;
    }
    if (!q_has(L->q, L->n, current)) q_push(L->q, &L->n, current);
    threads[current].state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond) {
    cond_t *C;
    lock_t *L;
    int t, h;
    if (!valid_cond(cond)) return -K_EINVAL;
    C = &conds[cond];
    if (C->n == 0) return 0;
    t = C->q[0];
    q_remove(C->q, &C->n, t);
    h = threads[t].wait_lock;
    L = &locks[h];
    q_push_front(L->q, &L->n, t);
    grant_if_free(h);
    return 0;
}

int k_cond_broadcast(int cond) {
    cond_t *C;
    int i, t;
    if (!valid_cond(cond)) return -K_EINVAL;
    C = &conds[cond];
    /* Insert in reverse FIFO so the waiters keep their relative order at the
     * front of the lock queue; only the front waiter may take a free lock. */
    for (i = C->n - 1; i >= 0; i--) {
        t = C->q[i];
        q_push_front(locks[threads[t].wait_lock].q,
                     &locks[threads[t].wait_lock].n, t);
    }
    for (i = 0; i < C->n; i++)
        grant_if_free(threads[C->q[i]].wait_lock);
    C->n = 0;
    return 0;
}

int k_cond_destroy(int cond) {
    if (!valid_cond(cond)) return -K_EINVAL;
    if (conds[cond].n > 0) return -K_EBUSY;
    conds[cond].used = 0;
    return 0;
}