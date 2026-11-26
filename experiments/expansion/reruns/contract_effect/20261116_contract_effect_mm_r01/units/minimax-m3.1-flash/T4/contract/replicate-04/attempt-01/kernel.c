#include "kernel.h"

typedef struct {
    int in_use;
    int owner;
    int waitq[K_MAX_THREADS];
    int waitq_len;
} k_lock_obj;

typedef struct {
    int in_use;
    int waitq[K_MAX_THREADS];
    int waitq_len;
} k_cond_obj;

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
    unsigned long ready_seq;
    int pending_cond;
    int pending_lock;
    int join_target;
    int join_done;
} k_thread_obj;

static k_thread_obj g_threads[K_MAX_THREADS];
static k_lock_obj g_locks[K_MAX_LOCKS];
static k_cond_obj g_conds[K_MAX_CONDS];

static int g_joiners[K_MAX_THREADS][K_MAX_THREADS];
static int g_joiners_len[K_MAX_THREADS];

static unsigned long g_seq;
static int g_current = K_TID_NONE;
static int g_in_step;

static int valid_lock(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && g_locks[h].in_use;
}

static int valid_cond(int h)
{
    return h >= 0 && h < K_MAX_CONDS && g_conds[h].in_use;
}

static void make_ready(int tid)
{
    g_threads[tid].state = K_READY;
    g_threads[tid].ready_seq = ++g_seq;
}

static int lq_contains(const k_lock_obj *l, int tid)
{
    int i;
    for (i = 0; i < l->waitq_len; i++) {
        if (l->waitq[i] == tid) {
            return 1;
        }
    }
    return 0;
}

static void lq_push_back(k_lock_obj *l, int tid)
{
    if (l->waitq_len < K_MAX_THREADS) {
        l->waitq[l->waitq_len++] = tid;
    }
}

static void lq_push_front(k_lock_obj *l, int tid)
{
    int i;
    if (l->waitq_len >= K_MAX_THREADS) {
        return;
    }
    for (i = l->waitq_len; i > 0; i--) {
        l->waitq[i] = l->waitq[i - 1];
    }
    l->waitq[0] = tid;
    l->waitq_len++;
}

static int lq_pop_front(k_lock_obj *l)
{
    int i, t;
    if (l->waitq_len == 0) {
        return K_TID_NONE;
    }
    t = l->waitq[0];
    for (i = 1; i < l->waitq_len; i++) {
        l->waitq[i - 1] = l->waitq[i];
    }
    l->waitq_len--;
    return t;
}

static int cq_contains(const k_cond_obj *c, int tid)
{
    int i;
    for (i = 0; i < c->waitq_len; i++) {
        if (c->waitq[i] == tid) {
            return 1;
        }
    }
    return 0;
}

static void cq_push_back(k_cond_obj *c, int tid)
{
    if (c->waitq_len < K_MAX_THREADS) {
        c->waitq[c->waitq_len++] = tid;
    }
}

static int cq_pop_front(k_cond_obj *c)
{
    int i, t;
    if (c->waitq_len == 0) {
        return K_TID_NONE;
    }
    t = c->waitq[0];
    for (i = 1; i < c->waitq_len; i++) {
        c->waitq[i - 1] = c->waitq[i];
    }
    c->waitq_len--;
    return t;
}

/* The caller must own the lock. Ownership passes directly to the longest
 * waiting thread, if any; otherwise the lock becomes free. */
static void lock_give_up(k_lock_obj *l)
{
    int t = lq_pop_front(l);
    if (t == K_TID_NONE) {
        l->owner = K_TID_NONE;
        return;
    }
    l->owner = t;
    make_ready(t);
}

static void joiner_add(int target, int tid)
{
    if (g_joiners_len[target] < K_MAX_THREADS) {
        g_joiners[target][g_joiners_len[target]++] = tid;
    }
}

static int pick_ready(void)
{
    int i, best = K_TID_NONE;
    unsigned long best_seq = 0;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state != K_READY) {
            continue;
        }
        if (best == K_TID_NONE || g_threads[i].ready_seq < best_seq ||
            (g_threads[i].ready_seq == best_seq && i < best)) {
            best = i;
            best_seq = g_threads[i].ready_seq;
        }
    }
    return best;
}

void k_init(void)
{
    int i, j;

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].state = K_UNUSED;
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_threads[i].ready_seq = 0;
        g_threads[i].pending_cond = K_HANDLE_NONE;
        g_threads[i].pending_lock = K_HANDLE_NONE;
        g_threads[i].join_target = K_TID_NONE;
        g_threads[i].join_done = 0;
        g_joiners_len[i] = 0;
        for (j = 0; j < K_MAX_THREADS; j++) {
            g_joiners[i][j] = K_TID_NONE;
        }
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].in_use = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].waitq_len = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].in_use = 0;
        g_conds[i].waitq_len = 0;
    }
    g_seq = 0;
    g_current = K_TID_NONE;
    g_in_step = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int tid;

    if (fn == NULL) {
        return K_TID_NONE;
    }
    for (tid = 0; tid < K_MAX_THREADS; tid++) {
        if (g_threads[tid].state == K_UNUSED || g_threads[tid].state == K_EXITED) {
            g_threads[tid].state = K_READY;
            g_threads[tid].fn = fn;
            g_threads[tid].arg = arg;
            g_threads[tid].ready_seq = ++g_seq;
            g_threads[tid].pending_cond = K_HANDLE_NONE;
            g_threads[tid].pending_lock = K_HANDLE_NONE;
            g_threads[tid].join_target = K_TID_NONE;
            g_threads[tid].join_done = 0;
            return tid;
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

int k_run(int max_steps)
{
    int steps = 0, t;

    if (max_steps < 0) {
        return -1;
    }
    while (steps < max_steps) {
        t = pick_ready();
        if (t == K_TID_NONE) {
            break;
        }
        g_current = t;
        g_in_step = 1;
        g_threads[t].fn(g_threads[t].arg);
        g_in_step = 0;
        g_current = K_TID_NONE;
        steps++;
        if (g_threads[t].state == K_READY) {
            g_threads[t].ready_seq = ++g_seq;
        }
    }
    return steps;
}

void k_yield(void)
{
    if (!g_in_step) {
        return;
    }
    g_threads[g_current].ready_seq = ++g_seq;
}

void k_exit(void)
{
    int i, n, t;
    int list[K_MAX_THREADS];

    if (!g_in_step) {
        return;
    }
    t = g_current;
    g_threads[t].state = K_EXITED;
    g_threads[t].pending_cond = K_HANDLE_NONE;
    g_threads[t].pending_lock = K_HANDLE_NONE;

    n = g_joiners_len[t];
    for (i = 0; i < n; i++) {
        list[i] = g_joiners[t][i];
    }
    g_joiners_len[t] = 0;
    for (i = 0; i < n; i++) {
        g_threads[list[i]].join_done = 1;
        make_ready(list[i]);
    }
}

int k_join(int tid)
{
    k_thread_obj *cur;

    if (!g_in_step) {
        return -K_EINVAL;
    }
    if (tid < 0 || tid >= K_MAX_THREADS) {
        return -K_EINVAL;
    }
    if (tid == g_current) {
        return -K_EINVAL;
    }
    cur = &g_threads[g_current];
    if (cur->join_target == tid && cur->join_done) {
        cur->join_target = K_TID_NONE;
        cur->join_done = 0;
        return 0;
    }
    if (g_threads[tid].state == K_UNUSED) {
        return -K_EINVAL;
    }
    if (g_threads[tid].state == K_EXITED) {
        return 0;
    }
    cur->join_target = tid;
    cur->join_done = 0;
    joiner_add(tid, g_current);
    cur->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void)
{
    int h;

    for (h = 0; h < K_MAX_LOCKS; h++) {
        if (!g_locks[h].in_use) {
            g_locks[h].in_use = 1;
            g_locks[h].owner = K_TID_NONE;
            g_locks[h].waitq_len = 0;
            return h;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    k_lock_obj *l;
    int cur;

    if (!g_in_step) {
        return -K_EINVAL;
    }
    if (!valid_lock(lock)) {
        return -K_EINVAL;
    }
    l = &g_locks[lock];
    cur = g_current;
    if (l->owner == cur) {
        return 0;
    }
    if (l->owner == K_TID_NONE) {
        l->owner = cur;
        return 0;
    }
    if (!lq_contains(l, cur)) {
        lq_push_back(l, cur);
    }
    g_threads[cur].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    k_lock_obj *l;

    if (!g_in_step) {
        return -K_EINVAL;
    }
    if (!valid_lock(lock)) {
        return -K_EINVAL;
    }
    l = &g_locks[lock];
    if (l->owner != g_current) {
        return -K_EPERM;
    }
    lock_give_up(l);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!valid_lock(lock)) {
        return -K_EINVAL;
    }
    if (g_locks[lock].owner != K_TID_NONE || g_locks[lock].waitq_len > 0) {
        return -K_EBUSY;
    }
    g_locks[lock].in_use = 0;
    g_locks[lock].owner = K_TID_NONE;
    g_locks[lock].waitq_len = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!valid_lock(lock)) {
        return K_TID_NONE;
    }
    return g_locks[lock].owner;
}

int k_cond_create(void)
{
    int h;

    for (h = 0; h < K_MAX_CONDS; h++) {
        if (!g_conds[h].in_use) {
            g_conds[h].in_use = 1;
            g_conds[h].waitq_len = 0;
            return h;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    k_cond_obj *c;
    k_lock_obj *l;
    k_thread_obj *cur;

    if (!g_in_step) {
        return -K_EINVAL;
    }
    if (!valid_cond(cond) || !valid_lock(lock)) {
        return -K_EINVAL;
    }
    c = &g_conds[cond];
    l = &g_locks[lock];
    cur = &g_threads[g_current];

    if (cur->pending_cond == cond) {
        /* Retry of a wait that was already signalled: the lock was handed
         * back before the thread became READY again. */
        cur->pending_cond = K_HANDLE_NONE;
        cur->pending_lock = K_HANDLE_NONE;
        if (l->owner != g_current) {
            return -K_EINVAL;
        }
        return 0;
    }
    if (l->owner != g_current) {
        return -K_EINVAL;
    }
    if (!cq_contains(c, g_current)) {
        cq_push_back(c, g_current);
    }
    cur->pending_cond = cond;
    cur->pending_lock = lock;
    lock_give_up(l);
    cur->state = K_BLOCKED;
    return K_PENDING;
}

/* Move the longest waiting thread of a condition to the front of its lock
 * queue. If that lock is free it takes the lock and becomes READY. */
static void cond_wake_one(k_cond_obj *c)
{
    int t = cq_pop_front(c);
    int lk;
    k_lock_obj *l;

    if (t == K_TID_NONE) {
        return;
    }
    lk = g_threads[t].pending_lock;
    if (!valid_lock(lk)) {
        make_ready(t);
        return;
    }
    l = &g_locks[lk];
    lq_push_front(l, t);
    if (l->owner == K_TID_NONE) {
        int h = lq_pop_front(l);
        if (h != K_TID_NONE) {
            l->owner = h;
            make_ready(h);
        }
    }
}

int k_cond_signal(int cond)
{
    if (!valid_cond(cond)) {
        return -K_EINVAL;
    }
    if (g_conds[cond].waitq_len == 0) {
        return 0;
    }
    cond_wake_one(&g_conds[cond]);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int i, n, t, lk;
    int waiters[K_MAX_THREADS];
    k_cond_obj *c;

    if (!valid_cond(cond)) {
        return -K_EINVAL;
    }
    c = &g_conds[cond];
    n = c->waitq_len;
    for (i = 0; i < n; i++) {
        waiters[i] = c->waitq[i];
    }
    c->waitq_len = 0;

    /* Push in reverse order so that the relative order of the waiters is
     * preserved at the front of their lock queues. */
    for (i = n - 1; i >= 0; i--) {
        t = waiters[i];
        lk = g_threads[t].pending_lock;
        if (valid_lock(lk)) {
            lq_push_front(&g_locks[lk], t);
        }
    }
    for (i = 0; i < n; i++) {
        t = waiters[i];
        lk = g_threads[t].pending_lock;
        if (!valid_lock(lk)) {
            continue;
        }
        if (g_locks[lk].owner == K_TID_NONE && g_locks[lk].waitq_len > 0) {
            int h = lq_pop_front(&g_locks[lk]);
            if (h != K_TID_NONE) {
                g_locks[lk].owner = h;
                make_ready(h);
            }
        }
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!valid_cond(cond)) {
        return -K_EINVAL;
    }
    if (g_conds[cond].waitq_len > 0) {
        return -K_EBUSY;
    }
    g_conds[cond].in_use = 0;
    g_conds[cond].waitq_len = 0;
    return 0;
}
