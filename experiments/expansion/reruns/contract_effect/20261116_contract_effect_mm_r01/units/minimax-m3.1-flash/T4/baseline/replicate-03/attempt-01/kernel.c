#include "kernel.h"

#define K_QUEUE_MAX K_MAX_THREADS

enum {
    KP_NONE = 0,
    KP_LOCK,
    KP_COND,
    KP_JOIN
};

typedef struct {
    int used;
    int owner;
    int q[K_QUEUE_MAX];
    int qlen;
} k_lock_t;

typedef struct {
    int used;
    int q[K_QUEUE_MAX];
    int qlen;
} k_cond_t;

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
    int ready_since;
    int pending;
    int pend_lock;
    int pend_cond;
    int pend_join;
} k_thread_t;

static k_thread_t g_threads[K_MAX_THREADS];
static k_lock_t g_locks[K_MAX_LOCKS];
static k_cond_t g_conds[K_MAX_CONDS];

static int g_ready[K_MAX_THREADS];
static int g_ready_len;
static int g_current = K_TID_NONE;
static int g_clock;

/* ---------------- ready queue ---------------- */

static void ready_insert(int tid)
{
    int pos = g_ready_len;
    int other;

    if (pos >= K_MAX_THREADS) return;

    while (pos > 0) {
        other = g_ready[pos - 1];
        if (g_threads[other].ready_since > g_threads[tid].ready_since ||
            (g_threads[other].ready_since == g_threads[tid].ready_since && other > tid)) {
            g_ready[pos] = other;
            pos--;
        } else {
            break;
        }
    }
    g_ready[pos] = tid;
    g_ready_len++;
}

static int ready_pop(void)
{
    int tid;
    int i;

    if (g_ready_len == 0) return K_TID_NONE;

    tid = g_ready[0];
    for (i = 1; i < g_ready_len; i++) g_ready[i - 1] = g_ready[i];
    g_ready_len--;
    return tid;
}

static void make_ready(int tid)
{
    g_threads[tid].state = K_READY;
    g_threads[tid].ready_since = g_clock;
    ready_insert(tid);
}

/* ---------------- lock wait queues ---------------- */

static void lq_push_back(k_lock_t *l, int tid)
{
    if (l->qlen < K_QUEUE_MAX) l->q[l->qlen++] = tid;
}

static void lq_push_front(k_lock_t *l, int tid)
{
    int i;

    if (l->qlen >= K_QUEUE_MAX) return;
    for (i = l->qlen; i > 0; i--) l->q[i] = l->q[i - 1];
    l->q[0] = tid;
    l->qlen++;
}

static int lq_pop_front(k_lock_t *l)
{
    int tid;
    int i;

    if (l->qlen == 0) return K_TID_NONE;
    tid = l->q[0];
    for (i = 1; i < l->qlen; i++) l->q[i - 1] = l->q[i];
    l->qlen--;
    return tid;
}

static void lq_remove(k_lock_t *l, int tid)
{
    int i;

    for (i = 0; i < l->qlen; i++) {
        if (l->q[i] == tid) {
            for (; i + 1 < l->qlen; i++) l->q[i] = l->q[i + 1];
            l->qlen--;
            return;
        }
    }
}

/* ---------------- cond wait queues ---------------- */

static void cq_push_back(k_cond_t *c, int tid)
{
    if (c->qlen < K_QUEUE_MAX) c->q[c->qlen++] = tid;
}

static int cq_pop_front(k_cond_t *c)
{
    int tid;
    int i;

    if (c->qlen == 0) return K_TID_NONE;
    tid = c->q[0];
    for (i = 1; i < c->qlen; i++) c->q[i - 1] = c->q[i];
    c->qlen--;
    return tid;
}

static void cq_remove(k_cond_t *c, int tid)
{
    int i;

    for (i = 0; i < c->qlen; i++) {
        if (c->q[i] == tid) {
            for (; i + 1 < c->qlen; i++) c->q[i] = c->q[i + 1];
            c->qlen--;
            return;
        }
    }
}

/* ---------------- helpers ---------------- */

static int lock_index(int handle)
{
    if (handle < 0 || handle >= K_MAX_LOCKS) return -1;
    if (!g_locks[handle].used) return -1;
    return handle;
}

static int cond_index(int handle)
{
    if (handle < 0 || handle >= K_MAX_CONDS) return -1;
    if (!g_conds[handle].used) return -1;
    return handle;
}

/* Drop a thread's outstanding blocking request and take it out of any queue. */
static void pending_clear(int tid)
{
    k_thread_t *t = &g_threads[tid];

    if (t->pending == KP_LOCK) {
        if (t->pend_lock >= 0 && t->pend_lock < K_MAX_LOCKS)
            lq_remove(&g_locks[t->pend_lock], tid);
    } else if (t->pending == KP_COND) {
        if (t->pend_cond >= 0 && t->pend_cond < K_MAX_CONDS)
            cq_remove(&g_conds[t->pend_cond], tid);
        if (t->pend_lock >= 0 && t->pend_lock < K_MAX_LOCKS)
            lq_remove(&g_locks[t->pend_lock], tid);
    }
    t->pending = KP_NONE;
}

/* Hand a free lock to the head of its wait queue, if any. */
static void lock_grant_head(int idx)
{
    k_lock_t *l = &g_locks[idx];
    int next;

    if (l->owner != K_TID_NONE || l->qlen == 0) return;

    next = lq_pop_front(l);
    l->owner = next;
    make_ready(next);
}

/* Owner releases the lock: ownership goes straight to the longest waiter. */
static void lock_release_internal(int idx)
{
    k_lock_t *l = &g_locks[idx];

    if (l->qlen > 0) {
        int next = lq_pop_front(l);
        l->owner = next;
        make_ready(next);
    } else {
        l->owner = K_TID_NONE;
    }
}

static void thread_exit(int tid)
{
    k_thread_t *t = &g_threads[tid];
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++)
        if (g_locks[i].used && g_locks[i].owner == tid)
            lock_release_internal(i);

    pending_clear(tid);

    t->state = K_EXITED;

    for (i = 0; i < K_MAX_THREADS; i++) {
        k_thread_t *j = &g_threads[i];
        if (j->state == K_BLOCKED && j->pending == KP_JOIN && j->pend_join == tid) {
            j->pending = KP_NONE;
            make_ready(i);
        }
    }
}

/* ---------------- public API ---------------- */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].state = K_UNUSED;
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_threads[i].ready_since = 0;
        g_threads[i].pending = KP_NONE;
        g_threads[i].pend_lock = -1;
        g_threads[i].pend_cond = -1;
        g_threads[i].pend_join = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].qlen = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].qlen = 0;
    }
    g_ready_len = 0;
    g_current = K_TID_NONE;
    g_clock = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == NULL) return K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_UNUSED) {
            g_threads[i].fn = fn;
            g_threads[i].arg = arg;
            g_threads[i].pending = KP_NONE;
            g_threads[i].pend_lock = -1;
            g_threads[i].pend_cond = -1;
            g_threads[i].pend_join = K_TID_NONE;
            g_threads[i].state = K_READY;
            g_threads[i].ready_since = g_clock;
            ready_insert(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return g_threads[tid].state;
}

int k_current(void)
{
    return g_current;
}

int k_run(int max_steps)
{
    int steps = 0;

    if (max_steps < 0) return -1;

    while (steps < max_steps) {
        int tid = ready_pop();
        k_thread_t *t;

        if (tid == K_TID_NONE) break;

        t = &g_threads[tid];
        g_current = tid;
        g_clock++;
        t->fn(t->arg);
        g_current = K_TID_NONE;

        if (t->state == K_READY) {
            t->ready_since = g_clock;
            ready_insert(tid);
        }
        steps++;
    }
    return steps;
}

void k_yield(void)
{
    if (g_current < 0) return;
    g_threads[g_current].ready_since = g_clock;
}

void k_exit(void)
{
    if (g_current < 0) return;
    thread_exit(g_current);
}

int k_join(int tid)
{
    k_thread_t *t;
    int self = g_current;

    if (tid < 0 || tid >= K_MAX_THREADS) return -K_EINVAL;
    if (g_threads[tid].state == K_UNUSED) return -K_EINVAL;
    if (self == tid) return -K_EINVAL;

    t = &g_threads[tid];
    if (t->state == K_EXITED) return 0;

    if (self < 0) return -K_EINVAL;

    if (g_threads[self].pending != KP_JOIN || g_threads[self].pend_join != tid)
        pending_clear(self);

    g_threads[self].pending = KP_JOIN;
    g_threads[self].pend_join = tid;
    g_threads[self].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int idx = lock_index(lock);
    int tid = g_current;
    k_lock_t *l;
    k_thread_t *t;

    if (idx < 0) return -K_EINVAL;
    if (tid < 0) return -K_EINVAL;

    l = &g_locks[idx];
    t = &g_threads[tid];

    if (t->pending == KP_LOCK && t->pend_lock == idx) {
        if (l->owner == tid) {
            t->pending = KP_NONE;
            return 0;
        }
        t->state = K_BLOCKED;
        return K_PENDING;
    }

    pending_clear(tid);

    if (l->owner == tid) return -K_EINVAL;

    if (l->owner == K_TID_NONE) {
        if (l->qlen == 0) {
            l->owner = tid;
            return 0;
        }
        lock_grant_head(idx);
    }

    lq_push_back(l, tid);
    t->pending = KP_LOCK;
    t->pend_lock = idx;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int idx = lock_index(lock);
    int tid = g_current;

    if (idx < 0) return -K_EINVAL;
    if (tid < 0) return -K_EPERM;
    if (g_locks[idx].owner != tid) return -K_EPERM;

    lock_release_internal(idx);
    return 0;
}

int k_lock_destroy(int lock)
{
    int idx = lock_index(lock);

    if (idx < 0) return -K_EINVAL;
    if (g_locks[idx].owner != K_TID_NONE) return -K_EBUSY;
    if (g_locks[idx].qlen > 0) return -K_EBUSY;

    g_locks[idx].used = 0;
    g_locks[idx].owner = K_TID_NONE;
    g_locks[idx].qlen = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    int idx = lock_index(lock);

    if (idx < 0) return K_TID_NONE;
    return g_locks[idx].owner;
}

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int ci = cond_index(cond);
    int li = lock_index(lock);
    int tid = g_current;
    k_thread_t *t;

    if (ci < 0 || li < 0) return -K_EINVAL;
    if (tid < 0) return -K_EINVAL;

    t = &g_threads[tid];

    if (t->pending == KP_COND && t->pend_cond == ci && t->pend_lock == li) {
        if (g_locks[li].owner == tid) {
            t->pending = KP_NONE;
            return 0;
        }
        t->state = K_BLOCKED;
        return K_PENDING;
    }

    pending_clear(tid);

    if (g_locks[li].owner != tid) return -K_EINVAL;

    lock_release_internal(li);

    cq_push_back(&g_conds[ci], tid);
    t->pending = KP_COND;
    t->pend_cond = ci;
    t->pend_lock = li;
    t->state = K_BLOCKED;
    return K_PENDING;
}

/* Move one waiter of a condition to the front of its lock's wait queue. */
static void cond_wake(k_cond_t *c)
{
    int tid = cq_pop_front(c);
    int li;
    k_lock_t *l;

    if (tid == K_TID_NONE) return;

    li = g_threads[tid].pend_lock;
    if (li < 0 || li >= K_MAX_LOCKS || !g_locks[li].used) {
        make_ready(tid);
        return;
    }

    l = &g_locks[li];
    if (l->owner == K_TID_NONE) {
        l->owner = tid;
    } else {
        lq_push_front(l, tid);
    }
    make_ready(tid);
}

int k_cond_signal(int cond)
{
    int ci = cond_index(cond);

    if (ci < 0) return 0;
    cond_wake(&g_conds[ci]);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int ci = cond_index(cond);
    int waiters[K_QUEUE_MAX];
    int n;
    int i;
    int li;

    if (ci < 0) return 0;

    n = g_conds[ci].qlen;
    for (i = 0; i < n; i++) waiters[i] = g_conds[ci].q[i];
    g_conds[ci].qlen = 0;

    for (li = 0; li < K_MAX_LOCKS; li++) {
        k_lock_t *l = &g_locks[li];
        int mine[K_QUEUE_MAX];
        int mn = 0;

        if (!l->used) continue;

        for (i = 0; i < n; i++)
            if (g_threads[waiters[i]].pend_lock == li) mine[mn++] = waiters[i];

        if (mn == 0) continue;

        for (i = mn - 1; i >= 0; i--) lq_push_front(l, mine[i]);

        if (l->owner == K_TID_NONE && l->qlen > 0) {
            int next = lq_pop_front(l);
            l->owner = next;
        }

        for (i = 0; i < mn; i++) make_ready(mine[i]);
    }

    for (i = 0; i < n; i++)
        if (g_threads[waiters[i]].pend_lock < 0 || g_threads[waiters[i]].pend_lock >= K_MAX_LOCKS ||
            !g_locks[g_threads[waiters[i]].pend_lock].used)
            make_ready(waiters[i]);

    return 0;
}

int k_cond_destroy(int cond)
{
    int ci = cond_index(cond);

    if (ci < 0) return -K_EINVAL;
    if (g_conds[ci].qlen > 0) return -K_EBUSY;

    g_conds[ci].used = 0;
    g_conds[ci].qlen = 0;
    return 0;
}
