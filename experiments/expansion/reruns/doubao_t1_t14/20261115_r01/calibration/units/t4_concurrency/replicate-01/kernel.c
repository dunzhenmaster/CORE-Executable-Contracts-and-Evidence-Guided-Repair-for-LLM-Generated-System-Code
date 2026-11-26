/*
 * Reference implementation of kernel.h, used to calibrate the hidden suite.
 * Not given to the coding agent. Follows the contract in harness/requirements.md.
 */
#include "kernel.h"

#define BLOCK_NONE 0
#define BLOCK_LOCK 1
#define BLOCK_COND 2
#define BLOCK_JOIN 3

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    unsigned long long ready_seq;  /* FIFO position in the READY queue */
    int block_kind;
    int block_handle;              /* lock/cond handle, or join target */
    unsigned long long join_seq;   /* FIFO order among joiners */
    int pending_cond;              /* queued for a lock because it was signalled */
    int cond_wake;                 /* granted the lock by a signal */
} thread_t;

typedef struct {
    int used;
    int owner;
    int waiters[K_MAX_THREADS];
    int n;
} lock_t;

typedef struct {
    int used;
    int waiters[K_MAX_THREADS];
    int locks[K_MAX_THREADS];      /* the lock each waiter released */
    int n;
} cond_t;

static thread_t g_t[K_MAX_THREADS];
static lock_t g_l[K_MAX_LOCKS];
static cond_t g_c[K_MAX_CONDS];
static unsigned long long g_seq;
static int g_current;
static int g_in_step;

static void make_ready(int tid) {
    g_t[tid].state = K_READY;
    g_t[tid].ready_seq = ++g_seq;
    g_t[tid].block_kind = BLOCK_NONE;
    g_t[tid].block_handle = -1;
}

static void block(int tid, int kind, int handle) {
    g_t[tid].state = K_BLOCKED;
    g_t[tid].block_kind = kind;
    g_t[tid].block_handle = handle;
}

static void lock_q_push(lock_t *l, int tid) {
    if (l->n < K_MAX_THREADS) l->waiters[l->n++] = tid;
}

static void lock_q_push_front(lock_t *l, int tid) {
    if (l->n >= K_MAX_THREADS) return;
    for (int i = l->n; i > 0; i--) l->waiters[i] = l->waiters[i - 1];
    l->waiters[0] = tid;
    l->n++;
}

static void lock_q_remove(lock_t *l, int tid) {
    for (int i = 0; i < l->n; i++) {
        if (l->waiters[i] != tid) continue;
        for (int j = i; j + 1 < l->n; j++) l->waiters[j] = l->waiters[j + 1];
        l->n--;
        return;
    }
}

static void grant_lock(lock_t *l, int tid, int from_cond) {
    l->owner = tid;
    g_t[tid].cond_wake = from_cond;
    g_t[tid].pending_cond = 0;
    make_ready(tid);
}

/* The owner gives up the lock: hand it to the longest-waiting queued thread. */
static void lock_handoff(lock_t *l) {
    if (l->n > 0) {
        int next = l->waiters[0];
        lock_q_remove(l, next);
        grant_lock(l, next, g_t[next].pending_cond);
    } else {
        l->owner = K_TID_NONE;
    }
}

static void cond_q_push(cond_t *c, int tid, int lock) {
    if (c->n >= K_MAX_THREADS) return;
    c->waiters[c->n] = tid;
    c->locks[c->n] = lock;
    c->n++;
}

static void cond_q_remove(cond_t *c, int idx) {
    for (int j = idx; j + 1 < c->n; j++) {
        c->waiters[j] = c->waiters[j + 1];
        c->locks[j] = c->locks[j + 1];
    }
    c->n--;
}

static int lock_valid(int h) { return h >= 0 && h < K_MAX_LOCKS && g_l[h].used; }
static int cond_valid(int h) { return h >= 0 && h < K_MAX_CONDS && g_c[h].used; }

static int pick_ready(void) {
    int best = K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (g_t[i].state != K_READY) continue;
        if (best == K_TID_NONE) { best = i; continue; }
        if (g_t[i].ready_seq < g_t[best].ready_seq ||
            (g_t[i].ready_seq == g_t[best].ready_seq && i < best))
            best = i;
    }
    return best;
}

void k_init(void) {
    for (int i = 0; i < K_MAX_THREADS; i++) {
        g_t[i].fn = NULL; g_t[i].arg = NULL; g_t[i].state = K_UNUSED;
        g_t[i].ready_seq = 0; g_t[i].block_kind = BLOCK_NONE; g_t[i].block_handle = -1;
        g_t[i].join_seq = 0; g_t[i].pending_cond = 0; g_t[i].cond_wake = 0;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) { g_l[i].used = 0; g_l[i].owner = K_TID_NONE; g_l[i].n = 0; }
    for (int i = 0; i < K_MAX_CONDS; i++) { g_c[i].used = 0; g_c[i].n = 0; }
    g_seq = 0;
    g_current = K_TID_NONE;
    g_in_step = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    if (fn == NULL) return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (g_t[i].state != K_UNUSED && g_t[i].state != K_EXITED) continue;
        g_t[i].fn = fn;
        g_t[i].arg = arg;
        g_t[i].pending_cond = 0;
        g_t[i].cond_wake = 0;
        make_ready(i);
        return i;
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return g_t[tid].state;
}

int k_current(void) { return g_current; }

int k_run(int max_steps) {
    if (max_steps < 0) return -1;
    int steps = 0;
    while (steps < max_steps) {
        int tid = pick_ready();
        if (tid == K_TID_NONE) break;
        g_current = tid;
        g_in_step = 1;
        g_t[tid].fn(g_t[tid].arg);
        g_in_step = 0;
        g_current = K_TID_NONE;
        if (g_t[tid].state == K_READY) g_t[tid].ready_seq = ++g_seq; /* back of the queue */
        steps++;
    }
    return steps;
}

void k_yield(void) {
    if (!g_in_step) return;
    g_t[g_current].ready_seq = ++g_seq;
}

void k_exit(void) {
    if (!g_in_step) return;
    int me = g_current;
    g_t[me].state = K_EXITED;
    /* wake joiners in the order they arrived */
    for (unsigned long long seq = 1; seq <= g_seq; seq++) {
        for (int i = 0; i < K_MAX_THREADS; i++) {
            if (g_t[i].state != K_BLOCKED || g_t[i].block_kind != BLOCK_JOIN) continue;
            if (g_t[i].block_handle != me || g_t[i].join_seq != seq) continue;
            make_ready(i);
        }
    }
}

int k_join(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) return -K_EINVAL;
    if (!g_in_step) return -K_EINVAL;
    if (tid == g_current) return -K_EINVAL;
    if (g_t[tid].state == K_UNUSED) return -K_EINVAL;   /* never spawned */
    if (g_t[tid].state == K_EXITED) return 0;
    g_t[g_current].join_seq = ++g_seq;
    block(g_current, BLOCK_JOIN, tid);
    return K_PENDING;
}

int k_lock_create(void) {
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (g_l[i].used) continue;
        g_l[i].used = 1;
        g_l[i].owner = K_TID_NONE;
        g_l[i].n = 0;
        return i;
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    if (!lock_valid(lock)) return -K_EINVAL;
    if (!g_in_step) return -K_EINVAL;
    lock_t *l = &g_l[lock];
    int me = g_current;
    if (l->owner == me) return 0; /* already granted (retry after a handoff) */
    if (l->owner == K_TID_NONE && l->n == 0) { l->owner = me; return 0; }
    /* queue up, once, in FIFO order, and block */
    int queued = 0;
    for (int i = 0; i < l->n; i++) if (l->waiters[i] == me) queued = 1;
    if (!queued) lock_q_push(l, me);
    block(me, BLOCK_LOCK, lock);
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (!lock_valid(lock)) return -K_EINVAL;
    if (!g_in_step) return -K_EINVAL;
    lock_t *l = &g_l[lock];
    if (l->owner != g_current) return -K_EPERM;
    lock_handoff(l);
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_valid(lock)) return K_TID_NONE;
    return g_l[lock].owner;
}

int k_lock_destroy(int lock) {
    if (!lock_valid(lock)) return -K_EINVAL;
    lock_t *l = &g_l[lock];
    if (l->owner != K_TID_NONE || l->n > 0) return -K_EBUSY;
    l->used = 0;
    return 0;
}

int k_cond_create(void) {
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (g_c[i].used) continue;
        g_c[i].used = 1;
        g_c[i].n = 0;
        return i;
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    if (!cond_valid(cond) || !lock_valid(lock)) return -K_EINVAL;
    if (!g_in_step) return -K_EINVAL;
    int me = g_current;
    if (g_t[me].cond_wake) { /* signalled and re-granted the lock: the wait is over */
        g_t[me].cond_wake = 0;
        return 0;
    }
    if (g_l[lock].owner != me) return -K_EINVAL;
    cond_q_push(&g_c[cond], me, lock);
    lock_handoff(&g_l[lock]);
    block(me, BLOCK_COND, cond);
    return K_PENDING;
}

/* Move one waiter of `c` to the front of its lock's queue. Grant it the lock
 * immediately only when `allow_grant` is set and the lock is free: broadcast
 * defers the grant so that the FIFO head (not the first waiter moved from the
 * back) receives the free lock. */
static void wake_cond_waiter(cond_t *c, int idx, int allow_grant) {
    int tid = c->waiters[idx];
    int lk = c->locks[idx];
    cond_q_remove(c, idx);
    lock_t *l = &g_l[lk];
    lock_q_push_front(l, tid);
    g_t[tid].pending_cond = 1;
    block(tid, BLOCK_LOCK, lk);
    if (allow_grant && l->owner == K_TID_NONE) {
        lock_q_remove(l, tid);
        grant_lock(l, tid, 1);
    }
}

int k_cond_signal(int cond) {
    if (!cond_valid(cond)) return -K_EINVAL;
    if (g_c[cond].n > 0) wake_cond_waiter(&g_c[cond], 0, 1); /* no waiter: nothing remembered */
    return 0;
}

int k_cond_broadcast(int cond) {
    if (!cond_valid(cond)) return -K_EINVAL;
    cond_t *c = &g_c[cond];
    int locks[K_MAX_THREADS];
    int nlocks = 0;
    /* Wake from the back so the waiters end up in front in FIFO order, but do
     * not grant the free lock during the move: the last waiter moved would get
     * it. Grant once per affected lock afterwards, to the queue head. */
    for (int idx = c->n - 1; idx >= 0; idx--) {
        if (nlocks < K_MAX_THREADS) locks[nlocks++] = c->locks[idx];
        wake_cond_waiter(c, idx, 0);
    }
    for (int i = 0; i < nlocks; i++) {
        lock_t *l = &g_l[locks[i]];
        if (l->owner == K_TID_NONE && l->n > 0) lock_handoff(l);
    }
    return 0;
}

int k_cond_destroy(int cond) {
    if (!cond_valid(cond)) return -K_EINVAL;
    if (g_c[cond].n > 0) return -K_EBUSY;
    g_c[cond].used = 0;
    return 0;
}
