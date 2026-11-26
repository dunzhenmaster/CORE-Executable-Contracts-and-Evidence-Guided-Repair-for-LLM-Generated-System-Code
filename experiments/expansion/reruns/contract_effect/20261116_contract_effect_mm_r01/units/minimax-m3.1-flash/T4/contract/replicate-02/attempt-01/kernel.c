#include "kernel.h"

#include <string.h>

#define K_QMAX K_MAX_THREADS

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
    long seq;
    int join_tid;
    int join_done;
    int cw_cond;
    int cw_lock;
    int cw_signaled;
    int joinq[K_QMAX];
    int joinq_len;
} k_thread_slot;

typedef struct {
    int in_use;
    int owner;
    int q[K_QMAX];
    int q_len;
} k_lock_slot;

typedef struct {
    int in_use;
    int q[K_QMAX];
    int q_len;
} k_cond_slot;

static k_thread_slot g_threads[K_MAX_THREADS];
static k_lock_slot g_locks[K_MAX_LOCKS];
static k_cond_slot g_conds[K_MAX_CONDS];

static long g_seq;
static int g_current = K_TID_NONE;
static int g_in_step;

static int q_contains(const int *q, int len, int tid)
{
    for (int i = 0; i < len; i++) {
        if (q[i] == tid) {
            return 1;
        }
    }
    return 0;
}

static void q_push_tail(int *q, int *len, int tid)
{
    if (*len >= K_QMAX) {
        return;
    }
    q[(*len)++] = tid;
}

static void q_push_head(int *q, int *len, int tid)
{
    if (*len >= K_QMAX) {
        return;
    }
    memmove(q + 1, q, (size_t)*len * sizeof(int));
    q[0] = tid;
    (*len)++;
}

static int q_pop_head(int *q, int *len)
{
    int t = q[0];
    if (*len > 1) {
        memmove(q, q + 1, (size_t)(*len - 1) * sizeof(int));
    }
    (*len)--;
    return t;
}

static void q_remove(int *q, int *len, int tid)
{
    for (int i = 0; i < *len; i++) {
        if (q[i] == tid) {
            if (i + 1 < *len) {
                memmove(q + i, q + i + 1, (size_t)(*len - i - 1) * sizeof(int));
            }
            (*len)--;
            return;
        }
    }
}

static int thread_valid(int tid)
{
    return tid >= 0 && tid < K_MAX_THREADS && g_threads[tid].state != K_UNUSED;
}

static int lock_valid(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && g_locks[h].in_use;
}

static int cond_valid(int h)
{
    return h >= 0 && h < K_MAX_CONDS && g_conds[h].in_use;
}

static void make_ready(int tid)
{
    g_threads[tid].state = K_READY;
    g_threads[tid].seq = g_seq++;
}

static void make_blocked(int tid)
{
    g_threads[tid].state = K_BLOCKED;
}

/* Owner slot is free: hand it to the longest waiting thread, if any. */
static void lock_grant_if_free(k_lock_slot *L)
{
    if (L->owner == K_TID_NONE && L->q_len > 0) {
        int h = q_pop_head(L->q, &L->q_len);
        L->owner = h;
        make_ready(h);
    }
}

/* §5.3: the owner gives the lock straight to the head of the wait queue. */
static void lock_release_to_waiter(k_lock_slot *L)
{
    if (L->q_len > 0) {
        int h = q_pop_head(L->q, &L->q_len);
        L->owner = h;
        make_ready(h);
    } else {
        L->owner = K_TID_NONE;
    }
}

void k_init(void)
{
    memset(g_threads, 0, sizeof(g_threads));
    memset(g_locks, 0, sizeof(g_locks));
    memset(g_conds, 0, sizeof(g_conds));
    g_seq = 0;
    g_current = K_TID_NONE;
    g_in_step = 0;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].state = K_UNUSED;
        g_threads[i].join_tid = K_TID_NONE;
        g_threads[i].cw_cond = K_HANDLE_NONE;
        g_threads[i].cw_lock = K_HANDLE_NONE;
    }
}

int k_spawn(k_thread_fn fn, void *arg)
{
    if (fn == NULL) {
        return K_TID_NONE;
    }
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_UNUSED || g_threads[i].state == K_EXITED) {
            g_threads[i].state = K_READY;
            g_threads[i].fn = fn;
            g_threads[i].arg = arg;
            g_threads[i].seq = g_seq++;
            g_threads[i].join_tid = K_TID_NONE;
            g_threads[i].join_done = 0;
            g_threads[i].cw_cond = K_HANDLE_NONE;
            g_threads[i].cw_lock = K_HANDLE_NONE;
            g_threads[i].cw_signaled = 0;
            g_threads[i].joinq_len = 0;
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS) {
        return K_UNUSED;
    }
    return g_threads[tid].state;
}

int k_current(void)
{
    return g_current;
}

static int pick_ready(void)
{
    int best = K_TID_NONE;
    long best_seq = 0;

    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state != K_READY) {
            continue;
        }
        if (best == K_TID_NONE || g_threads[i].seq < best_seq ||
            (g_threads[i].seq == best_seq && i < best)) {
            best = i;
            best_seq = g_threads[i].seq;
        }
    }
    return best;
}

int k_run(int max_steps)
{
    int saved_current = g_current;
    int saved_in_step = g_in_step;
    int steps = 0;

    if (max_steps < 0) {
        return -1;
    }

    while (steps < max_steps) {
        int tid = pick_ready();
        if (tid == K_TID_NONE) {
            break;
        }
        g_current = tid;
        g_in_step = 1;
        g_threads[tid].fn(g_threads[tid].arg);
        g_in_step = 0;
        g_current = K_TID_NONE;
        steps++;
        if (g_threads[tid].state == K_READY) {
            g_threads[tid].seq = g_seq++;
        }
    }

    g_current = saved_current;
    g_in_step = saved_in_step;
    return steps;
}

void k_yield(void)
{
    if (!g_in_step || g_current == K_TID_NONE) {
        return;
    }
    g_threads[g_current].seq = g_seq++;
}

void k_exit(void)
{
    if (!g_in_step || g_current == K_TID_NONE) {
        return;
    }
    int tid = g_current;
    g_threads[tid].state = K_EXITED;
    for (int i = 0; i < g_threads[tid].joinq_len; i++) {
        int j = g_threads[tid].joinq[i];
        g_threads[j].join_done = 1;
        make_ready(j);
    }
    g_threads[tid].joinq_len = 0;
}

int k_join(int tid)
{
    if (!g_in_step || g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (tid < 0 || tid >= K_MAX_THREADS) {
        return -K_EINVAL;
    }
    if (g_threads[g_current].join_tid == tid && g_threads[g_current].join_done) {
        g_threads[g_current].join_tid = K_TID_NONE;
        g_threads[g_current].join_done = 0;
        return 0;
    }
    if (tid == g_current) {
        return -K_EINVAL;
    }
    if (!thread_valid(tid)) {
        return -K_EINVAL;
    }
    if (g_threads[tid].state == K_EXITED) {
        return 0;
    }

    if (!q_contains(g_threads[tid].joinq, g_threads[tid].joinq_len, g_current)) {
        q_push_tail(g_threads[tid].joinq, &g_threads[tid].joinq_len, g_current);
    }
    g_threads[g_current].join_tid = tid;
    g_threads[g_current].join_done = 0;
    make_blocked(g_current);
    return K_PENDING;
}

int k_lock_create(void)
{
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].in_use) {
            g_locks[i].in_use = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].q_len = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    if (!g_in_step || g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    k_lock_slot *L = &g_locks[lock];
    int me = g_current;

    if (L->owner == me) {
        return 0;
    }
    if (L->owner == K_TID_NONE && L->q_len == 0) {
        L->owner = me;
        return 0;
    }
    if (!q_contains(L->q, L->q_len, me)) {
        q_push_tail(L->q, &L->q_len, me);
    }
    lock_grant_if_free(L);
    make_blocked(me);
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!g_in_step || g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    k_lock_slot *L = &g_locks[lock];
    int me = g_current;

    if (L->owner != me) {
        return -K_EPERM;
    }
    lock_release_to_waiter(L);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    if (g_locks[lock].owner != K_TID_NONE || g_locks[lock].q_len > 0) {
        return -K_EBUSY;
    }
    g_locks[lock].in_use = 0;
    g_locks[lock].owner = K_TID_NONE;
    g_locks[lock].q_len = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock)) {
        return K_TID_NONE;
    }
    return g_locks[lock].owner;
}

int k_cond_create(void)
{
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].in_use) {
            g_conds[i].in_use = 1;
            g_conds[i].q_len = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

/* Move a woken condition waiter to the front of its lock queue. */
static void cond_wake_waiter(int w)
{
    k_thread_slot *W = &g_threads[w];
    int lock = W->cw_lock;
    if (!lock_valid(lock)) {
        W->cw_cond = K_HANDLE_NONE;
        W->cw_lock = K_HANDLE_NONE;
        W->cw_signaled = 0;
        return;
    }
    W->cw_signaled = 1;
    k_lock_slot *L = &g_locks[lock];
    q_remove(L->q, &L->q_len, w);
    q_push_head(L->q, &L->q_len, w);
}

int k_cond_wait(int cond, int lock)
{
    if (!g_in_step || g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (!cond_valid(cond) || !lock_valid(lock)) {
        return -K_EINVAL;
    }
    int me = g_current;
    k_thread_slot *meT = &g_threads[me];

    if (meT->cw_cond != K_HANDLE_NONE) {
        /* Retry of a wait that is still pending. */
        if (!meT->cw_signaled) {
            make_blocked(me);
            return K_PENDING;
        }
        if (!lock_valid(meT->cw_lock)) {
            meT->cw_cond = K_HANDLE_NONE;
            meT->cw_lock = K_HANDLE_NONE;
            meT->cw_signaled = 0;
            return -K_EINVAL;
        }
        k_lock_slot *L = &g_locks[meT->cw_lock];
        if (L->owner == me) {
            meT->cw_cond = K_HANDLE_NONE;
            meT->cw_lock = K_HANDLE_NONE;
            meT->cw_signaled = 0;
            return 0;
        }
        if (L->owner == K_TID_NONE && L->q_len == 0) {
            L->owner = me;
            meT->cw_cond = K_HANDLE_NONE;
            meT->cw_lock = K_HANDLE_NONE;
            meT->cw_signaled = 0;
            return 0;
        }
        if (!q_contains(L->q, L->q_len, me)) {
            q_push_head(L->q, &L->q_len, me);
        }
        lock_grant_if_free(L);
        make_blocked(me);
        return K_PENDING;
    }

    /* First wait: the caller must own the lock. */
    if (g_locks[lock].owner != me) {
        return -K_EINVAL;
    }
    k_cond_slot *C = &g_conds[cond];
    if (!q_contains(C->q, C->q_len, me)) {
        q_push_tail(C->q, &C->q_len, me);
    }
    meT->cw_cond = cond;
    meT->cw_lock = lock;
    meT->cw_signaled = 0;

    lock_release_to_waiter(&g_locks[lock]);
    make_blocked(me);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    if (!cond_valid(cond)) {
        return -K_EINVAL;
    }
    k_cond_slot *C = &g_conds[cond];
    if (C->q_len == 0) {
        return 0;
    }
    int w = q_pop_head(C->q, &C->q_len);
    cond_wake_waiter(w);
    if (lock_valid(g_threads[w].cw_lock)) {
        lock_grant_if_free(&g_locks[g_threads[w].cw_lock]);
    }
    return 0;
}

int k_cond_broadcast(int cond)
{
    if (!cond_valid(cond)) {
        return -K_EINVAL;
    }
    k_cond_slot *C = &g_conds[cond];
    int n = C->q_len;
    if (n == 0) {
        return 0;
    }
    int waiters[K_QMAX];
    memcpy(waiters, C->q, (size_t)n * sizeof(int));
    C->q_len = 0;

    int touched[K_MAX_LOCKS];
    int touched_len = 0;

    /* Push in reverse so that the oldest waiter ends up first in the queue. */
    for (int i = n - 1; i >= 0; i--) {
        int w = waiters[i];
        int lock = g_threads[w].cw_lock;
        cond_wake_waiter(w);
        if (lock_valid(lock) && !q_contains(touched, touched_len, lock)) {
            q_push_tail(touched, &touched_len, lock);
        }
    }
    for (int i = 0; i < touched_len; i++) {
        lock_grant_if_free(&g_locks[touched[i]]);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond)) {
        return -K_EINVAL;
    }
    if (g_conds[cond].q_len > 0) {
        return -K_EBUSY;
    }
    g_conds[cond].in_use = 0;
    g_conds[cond].q_len = 0;
    return 0;
}
