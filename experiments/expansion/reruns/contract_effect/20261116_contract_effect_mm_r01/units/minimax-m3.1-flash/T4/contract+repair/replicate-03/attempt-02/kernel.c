#include "kernel.h"

enum { P_NONE = 0, P_JOIN, P_COND };

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
    int pending;      /* P_NONE / P_JOIN / P_COND: the blocking call in flight */
    int pend_cond;
    int pend_lock;
    int pend_tid;
    int granted;      /* the pending call has completed and may return 0 */
} kthread;

typedef struct {
    int used;
    int owner;
    int q[K_MAX_THREADS];
    int qlen;
} klock;

typedef struct {
    int used;
    int q[K_MAX_THREADS];
    int qlen;
} kcond;

static kthread g_threads[K_MAX_THREADS];
static klock   g_locks[K_MAX_LOCKS];
static kcond   g_conds[K_MAX_CONDS];

static int g_current = K_TID_NONE;

static int g_ready[K_MAX_THREADS];
static int g_ready_len;

static int g_joiners[K_MAX_THREADS][K_MAX_THREADS];
static int g_joiners_len[K_MAX_THREADS];

/* ---------------------------------------------------------------- queues */

static int q_find(const int *q, int len, int tid)
{
    for (int i = 0; i < len; i++) {
        if (q[i] == tid) {
            return i;
        }
    }
    return -1;
}

static void q_remove(int *q, int *len, int tid)
{
    int i = q_find(q, *len, tid);
    if (i < 0) {
        return;
    }
    for (int j = i; j < *len - 1; j++) {
        q[j] = q[j + 1];
    }
    (*len)--;
}

static void q_push_back(int *q, int *len, int tid)
{
    q_remove(q, len, tid);
    q[(*len)++] = tid;
}

static void q_push_front(int *q, int *len, int tid)
{
    if (q_find(q, *len, tid) >= 0) {
        return;
    }
    for (int i = *len; i > 0; i--) {
        q[i] = q[i - 1];
    }
    q[0] = tid;
    (*len)++;
}

static int q_pop_front(int *q, int *len)
{
    if (*len == 0) {
        return K_TID_NONE;
    }
    int tid = q[0];
    for (int i = 0; i < *len - 1; i++) {
        q[i] = q[i + 1];
    }
    (*len)--;
    return tid;
}

static void ready_push(int tid)
{
    q_push_back(g_ready, &g_ready_len, tid);
}

static void ready_remove(int tid)
{
    q_remove(g_ready, &g_ready_len, tid);
}

static void thread_block(int tid)
{
    g_threads[tid].state = K_BLOCKED;
    ready_remove(tid);
}

/* ------------------------------------------------------------- lifecycle */

void k_init(void)
{
    for (int i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].state = K_UNUSED;
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_threads[i].pending = P_NONE;
        g_threads[i].pend_cond = K_HANDLE_NONE;
        g_threads[i].pend_lock = K_HANDLE_NONE;
        g_threads[i].pend_tid = K_TID_NONE;
        g_threads[i].granted = 0;
        g_joiners_len[i] = 0;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].qlen = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].qlen = 0;
    }
    g_ready_len = 0;
    g_current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    if (fn == NULL) {
        return K_TID_NONE;
    }
    int slot = -1;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_UNUSED || g_threads[i].state == K_EXITED) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return K_TID_NONE;
    }
    g_threads[slot].state = K_READY;
    g_threads[slot].fn = fn;
    g_threads[slot].arg = arg;
    g_threads[slot].pending = P_NONE;
    g_threads[slot].pend_cond = K_HANDLE_NONE;
    g_threads[slot].pend_lock = K_HANDLE_NONE;
    g_threads[slot].pend_tid = K_TID_NONE;
    g_threads[slot].granted = 0;
    ready_push(slot);
    return slot;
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

int k_run(int max_steps)
{
    if (max_steps < 0) {
        return -1;
    }
    int steps = 0;
    while (steps < max_steps && g_ready_len > 0) {
        int tid = q_pop_front(g_ready, &g_ready_len);
        if (g_threads[tid].state != K_READY) {
            continue;
        }
        g_current = tid;
        g_threads[tid].fn(g_threads[tid].arg);
        g_current = K_TID_NONE;
        steps++;
        if (g_threads[tid].state == K_READY) {
            ready_push(tid);
        }
    }
    return steps;
}

void k_yield(void)
{
    if (g_current == K_TID_NONE) {
        return;
    }
    ready_push(g_current);
}

void k_exit(void)
{
    if (g_current == K_TID_NONE) {
        return;
    }
    int me = g_current;
    g_threads[me].state = K_EXITED;
    g_threads[me].pending = P_NONE;
    ready_remove(me);

    /* wake every thread blocked in k_join(me), in join order */
    int n = g_joiners_len[me];
    for (int i = 0; i < n; i++) {
        int w = g_joiners[me][i];
        g_threads[w].granted = 1;
        g_threads[w].state = K_READY;
        ready_push(w);
    }
    g_joiners_len[me] = 0;
}

int k_join(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS) {
        return -K_EINVAL;
    }
    if (g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (tid == g_current) {
        return -K_EINVAL;
    }
    int me = g_current;

    if (g_threads[me].pending == P_JOIN && g_threads[me].pend_tid == tid) {
        if (g_threads[me].granted) {
            g_threads[me].pending = P_NONE;
            g_threads[me].granted = 0;
            return 0;
        }
        /* still waiting: block again, keeping our place in the join queue */
        thread_block(me);
        return K_PENDING;
    }
    if (g_threads[tid].state == K_UNUSED) {
        return -K_EINVAL;
    }
    if (g_threads[tid].state == K_EXITED) {
        return 0;
    }

    g_threads[me].pending = P_JOIN;
    g_threads[me].pend_tid = tid;
    g_threads[me].granted = 0;
    q_push_back(g_joiners[tid], &g_joiners_len[tid], me);
    thread_block(me);
    return K_PENDING;
}

/* ----------------------------------------------------------------- locks */

static int lock_valid(int l)
{
    return l >= 0 && l < K_MAX_LOCKS && g_locks[l].used;
}

int k_lock_create(void)
{
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

/* Owner hands the lock to the longest-waiting queued thread, if any. */
static void lock_release_internal(int l)
{
    if (g_locks[l].qlen > 0) {
        int w = q_pop_front(g_locks[l].q, &g_locks[l].qlen);
        g_locks[l].owner = w;
        g_threads[w].state = K_READY;
        ready_push(w);
    } else {
        g_locks[l].owner = K_TID_NONE;
    }
}

int k_lock_acquire(int l)
{
    if (!lock_valid(l)) {
        return -K_EINVAL;
    }
    if (g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    int me = g_current;
    if (g_locks[l].owner == me) {
        /* ownership was already handed over to us: the retry completes */
        return 0;
    }
    if (g_locks[l].owner == K_TID_NONE && g_locks[l].qlen == 0) {
        g_locks[l].owner = me;
        return 0;
    }
    if (q_find(g_locks[l].q, g_locks[l].qlen, me) < 0) {
        q_push_back(g_locks[l].q, &g_locks[l].qlen, me);
    }
    thread_block(me);
    return K_PENDING;
}

int k_lock_release(int l)
{
    if (!lock_valid(l)) {
        return -K_EINVAL;
    }
    if (g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (g_locks[l].owner != g_current) {
        return -K_EPERM;
    }
    lock_release_internal(l);
    return 0;
}

int k_lock_destroy(int l)
{
    if (!lock_valid(l)) {
        return -K_EINVAL;
    }
    if (g_locks[l].owner != K_TID_NONE || g_locks[l].qlen > 0) {
        return -K_EBUSY;
    }
    g_locks[l].used = 0;
    g_locks[l].owner = K_TID_NONE;
    g_locks[l].qlen = 0;
    return 0;
}

int k_lock_owner(int l)
{
    if (!lock_valid(l)) {
        return K_TID_NONE;
    }
    return g_locks[l].owner;
}

/* ------------------------------------------------------ condition variables */

static int cond_valid(int c)
{
    return c >= 0 && c < K_MAX_CONDS && g_conds[c].used;
}

int k_cond_create(void)
{
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int c, int l)
{
    if (!cond_valid(c) || !lock_valid(l)) {
        return -K_EINVAL;
    }
    if (g_current == K_TID_NONE) {
        return -K_EINVAL;
    }
    int me = g_current;

    if (g_threads[me].pending == P_COND && g_threads[me].pend_cond == c &&
        g_threads[me].pend_lock == l) {
        if (g_threads[me].granted) {
            g_threads[me].pending = P_NONE;
            g_threads[me].granted = 0;
            return 0;
        }
    }
    if (g_locks[l].owner != me) {
        return -K_EINVAL;
    }

    g_threads[me].pending = P_COND;
    g_threads[me].pend_cond = c;
    g_threads[me].pend_lock = l;
    g_threads[me].granted = 0;
    q_push_back(g_conds[c].q, &g_conds[c].qlen, me);

    /* release the lock, handing it to the head of the lock queue if any */
    lock_release_internal(l);

    thread_block(me);
    return K_PENDING;
}

int k_cond_signal(int c)
{
    if (!cond_valid(c)) {
        return -K_EINVAL;
    }
    if (g_conds[c].qlen == 0) {
        return 0;
    }
    int w = q_pop_front(g_conds[c].q, &g_conds[c].qlen);
    int l = g_threads[w].pend_lock;
    g_threads[w].granted = 1;

    if (g_locks[l].owner == K_TID_NONE && g_locks[l].qlen == 0) {
        g_locks[l].owner = w;
        g_threads[w].state = K_READY;
        ready_push(w);
    } else {
        /* stays BLOCKED until it owns the lock again */
        q_push_front(g_locks[l].q, &g_locks[l].qlen, w);
    }
    return 0;
}

int k_cond_broadcast(int c)
{
    if (!cond_valid(c)) {
        return -K_EINVAL;
    }
    int n = g_conds[c].qlen;
    int waiters[K_MAX_THREADS];
    for (int i = 0; i < n; i++) {
        waiters[i] = q_pop_front(g_conds[c].q, &g_conds[c].qlen);
    }
    /* push each waiter to the front of its lock queue, keeping FIFO order */
    for (int i = n - 1; i >= 0; i--) {
        int w = waiters[i];
        g_threads[w].granted = 1;
        q_push_front(g_locks[g_threads[w].pend_lock].q,
                     &g_locks[g_threads[w].pend_lock].qlen, w);
    }
    /* only the head of each lock queue takes the lock if it is free */
    for (int i = 0; i < n; i++) {
        int l = g_threads[waiters[i]].pend_lock;
        if (g_locks[l].owner == K_TID_NONE && g_locks[l].qlen > 0) {
            int w = q_pop_front(g_locks[l].q, &g_locks[l].qlen);
            g_locks[l].owner = w;
            g_threads[w].state = K_READY;
            ready_push(w);
        }
    }
    return 0;
}

int k_cond_destroy(int c)
{
    if (!cond_valid(c)) {
        return -K_EINVAL;
    }
    if (g_conds[c].qlen > 0) {
        return -K_EBUSY;
    }
    g_conds[c].used = 0;
    g_conds[c].qlen = 0;
    return 0;
}
