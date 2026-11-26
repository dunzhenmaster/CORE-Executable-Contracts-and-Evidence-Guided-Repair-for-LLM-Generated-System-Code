#include "kernel.h"

#define PEND_NONE  0
#define PEND_ACQ   1
#define PEND_WAIT  2
#define PEND_JOIN  3

typedef struct {
    int t[K_MAX_THREADS];
    int n;
} queue;

static struct {
    k_thread_fn fn;
    void *arg;
    int state;
    unsigned long seq;
    int pend_kind;
    int pend_lock;
    int pend_cond;
    int pend_tid;
    int wait_phase; /* 0: on cond, 1: signaled, waiting for lock */
} th[K_MAX_THREADS];

static struct {
    int used;
    int owner;
    queue q;
} lk[K_MAX_LOCKS];

static struct {
    int used;
    queue q;
} cd[K_MAX_CONDS];

static unsigned long next_seq;
static int current;

static void q_insert(queue *q, int pos, int tid) {
    for (int i = q->n; i > pos; i--) q->t[i] = q->t[i - 1];
    q->t[pos] = tid;
    q->n++;
}

static void q_push_back(queue *q, int tid) { q_insert(q, q->n, tid); }

static int q_pop_front(queue *q) {
    int tid = q->t[0];
    for (int i = 1; i < q->n; i++) q->t[i - 1] = q->t[i];
    q->n--;
    return tid;
}

static int q_contains(const queue *q, int tid) {
    for (int i = 0; i < q->n; i++)
        if (q->t[i] == tid) return 1;
    return 0;
}

static void make_ready(int tid) {
    th[tid].state = K_READY;
    th[tid].seq = next_seq++;
}

static int valid_lock(int lock) {
    return lock >= 0 && lock < K_MAX_LOCKS && lk[lock].used;
}

static int valid_cond(int cond) {
    return cond >= 0 && cond < K_MAX_CONDS && cd[cond].used;
}

/* Hand ownership to the longest-waiting queued thread, if any. */
static void lock_handoff(int lock) {
    if (lk[lock].q.n > 0) {
        int w = q_pop_front(&lk[lock].q);
        lk[lock].owner = w;
        if (th[w].state == K_BLOCKED) make_ready(w);
    } else {
        lk[lock].owner = K_TID_NONE;
    }
}

void k_init(void) {
    for (int i = 0; i < K_MAX_THREADS; i++) {
        th[i].fn = NULL;
        th[i].arg = NULL;
        th[i].state = K_UNUSED;
        th[i].seq = 0;
        th[i].pend_kind = PEND_NONE;
        th[i].pend_lock = K_HANDLE_NONE;
        th[i].pend_cond = K_HANDLE_NONE;
        th[i].pend_tid = K_TID_NONE;
        th[i].wait_phase = 0;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        lk[i].used = 0;
        lk[i].owner = K_TID_NONE;
        lk[i].q.n = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        cd[i].used = 0;
        cd[i].q.n = 0;
    }
    next_seq = 0;
    current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg) {
    if (fn == NULL) return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (th[i].state == K_UNUSED || th[i].state == K_EXITED) {
            th[i].fn = fn;
            th[i].arg = arg;
            th[i].pend_kind = PEND_NONE;
            th[i].pend_lock = K_HANDLE_NONE;
            th[i].pend_cond = K_HANDLE_NONE;
            th[i].pend_tid = K_TID_NONE;
            th[i].wait_phase = 0;
            make_ready(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return th[tid].state;
}

int k_current(void) { return current; }

int k_run(int max_steps) {
    if (max_steps < 0) return -1;
    int steps = 0;
    while (steps < max_steps) {
        int best = K_TID_NONE;
        for (int i = 0; i < K_MAX_THREADS; i++) {
            if (th[i].state != K_READY) continue;
            if (best == K_TID_NONE || th[i].seq < th[best].seq ||
                (th[i].seq == th[best].seq && i < best))
                best = i;
        }
        if (best == K_TID_NONE) break;
        current = best;
        th[best].fn(th[best].arg);
        current = K_TID_NONE;
        if (th[best].state == K_READY) th[best].seq = next_seq++;
        steps++;
    }
    return steps;
}

void k_yield(void) {
    if (current != K_TID_NONE && th[current].state == K_READY)
        th[current].seq = next_seq++;
}

void k_exit(void) {
    if (current == K_TID_NONE) return;
    th[current].state = K_EXITED;
    th[current].pend_kind = PEND_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (th[i].state == K_BLOCKED && th[i].pend_kind == PEND_JOIN &&
            th[i].pend_tid == current)
            make_ready(i);
    }
}

int k_join(int tid) {
    if (current == K_TID_NONE) return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS || th[tid].state == K_UNUSED ||
        tid == current)
        return -K_EINVAL;
    if (th[tid].state == K_EXITED) {
        th[current].pend_kind = PEND_NONE;
        return 0;
    }
    th[current].pend_kind = PEND_JOIN;
    th[current].pend_tid = tid;
    th[current].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void) {
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!lk[i].used) {
            lk[i].used = 1;
            lk[i].owner = K_TID_NONE;
            lk[i].q.n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    if (!valid_lock(lock) || current == K_TID_NONE) return -K_EINVAL;
    if (lk[lock].owner == current) {
        if (th[current].pend_kind == PEND_ACQ) th[current].pend_kind = PEND_NONE;
        return 0;
    }
    if (lk[lock].owner == K_TID_NONE) {
        lk[lock].owner = current;
        return 0;
    }
    if (!q_contains(&lk[lock].q, current))
        q_push_back(&lk[lock].q, current);
    th[current].pend_kind = PEND_ACQ;
    th[current].pend_lock = lock;
    th[current].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (!valid_lock(lock) || current == K_TID_NONE) return -K_EINVAL;
    if (lk[lock].owner != current) return -K_EPERM;
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (!valid_lock(lock)) return -K_EINVAL;
    if (lk[lock].owner != K_TID_NONE || lk[lock].q.n > 0) return -K_EBUSY;
    lk[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!valid_lock(lock)) return K_TID_NONE;
    return lk[lock].owner;
}

int k_cond_create(void) {
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!cd[i].used) {
            cd[i].used = 1;
            cd[i].q.n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    if (!valid_cond(cond) || !valid_lock(lock) || current == K_TID_NONE)
        return -K_EINVAL;
    if (th[current].pend_kind == PEND_WAIT && th[current].pend_cond == cond &&
        th[current].pend_lock == lock) {
        /* Retried after being signaled: complete once we own the lock. */
        if (lk[lock].owner == current) {
            th[current].pend_kind = PEND_NONE;
            return 0;
        }
        th[current].state = K_BLOCKED;
        return K_PENDING;
    }
    if (lk[lock].owner != current) return -K_EINVAL;
    lock_handoff(lock);
    q_push_back(&cd[cond].q, current);
    th[current].pend_kind = PEND_WAIT;
    th[current].pend_cond = cond;
    th[current].pend_lock = lock;
    th[current].wait_phase = 0;
    th[current].state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond) {
    if (!valid_cond(cond) || cd[cond].q.n == 0) return 0;
    int lock = th[cd[cond].q.t[0]].pend_lock;
    int w = q_pop_front(&cd[cond].q);
    th[w].wait_phase = 1;
    q_insert(&lk[lock].q, 0, w);
    make_ready(w);
    if (lk[lock].owner == K_TID_NONE)
        lk[lock].owner = q_pop_front(&lk[lock].q);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (!valid_cond(cond) || cd[cond].q.n == 0) return 0;
    int n = cd[cond].q.n;
    int lock = th[cd[cond].q.t[0]].pend_lock;
    for (int i = 0; i < n; i++) {
        int w = cd[cond].q.t[i];
        th[w].wait_phase = 1;
        q_insert(&lk[lock].q, i, w);
        make_ready(w);
    }
    cd[cond].q.n = 0;
    if (lk[lock].owner == K_TID_NONE && lk[lock].q.n > 0)
        lk[lock].owner = q_pop_front(&lk[lock].q);
    return 0;
}

int k_cond_destroy(int cond) {
    if (!valid_cond(cond)) return -K_EINVAL;
    if (cd[cond].q.n > 0) return -K_EBUSY;
    cd[cond].used = 0;
    return 0;
}