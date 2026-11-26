/*
 * Deterministic cooperative kernel.
 *
 * There is no real concurrency: k_run() dispatches READY threads one at a
 * time.  A blocking call (lock acquire, condition wait, join) parks the
 * caller, records the pending operation and returns K_PENDING; the thread
 * function must return immediately and is re-invoked later, when the call is
 * retried and either completes or blocks again.
 */

#include "kernel.h"

#include <string.h>

/* Pending-operation kinds kept per blocked thread. */
#define PEND_NONE 0
#define PEND_LOCK 1
#define PEND_COND 2
#define PEND_JOIN 3

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;         /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    int pending;       /* pending operation kind */
    int pa, pb;        /* pending operation arguments */
    int join_notified; /* target of the pending join has exited */
    int joiners[K_MAX_THREADS];
    int njoin;
} k_thread_t;

typedef struct {
    int used;
    int owner;         /* tid or K_TID_NONE */
    int waiters[K_MAX_THREADS];
    int nwait;
} k_lock_t;

typedef struct {
    int used;
    int waiters[K_MAX_THREADS];
    int nwait;
} k_cond_t;

static k_thread_t g_threads[K_MAX_THREADS];
static k_lock_t g_locks[K_MAX_LOCKS];
static k_cond_t g_conds[K_MAX_CONDS];

static int g_ready[K_MAX_THREADS];
static int g_ready_n;
static int g_current = K_TID_NONE;

/* ---------------------------------------------------------------- queues */

static void q_push_back(int *arr, int *n, int tid)
{
    int i;
    for (i = 0; i < *n; i++)
        if (arr[i] == tid)
            return;
    if (*n < K_MAX_THREADS)
        arr[(*n)++] = tid;
}

static void q_push_front(int *arr, int *n, int tid)
{
    int i;
    for (i = 0; i < *n; i++)
        if (arr[i] == tid)
            return;
    if (*n >= K_MAX_THREADS)
        return;
    for (i = *n; i > 0; i--)
        arr[i] = arr[i - 1];
    arr[0] = tid;
    (*n)++;
}

/* Insert tid at position pos, keeping the order of the other entries. */
static void q_insert_at(int *arr, int *n, int tid, int pos)
{
    int i;
    for (i = 0; i < *n; i++)
        if (arr[i] == tid)
            return;
    if (*n >= K_MAX_THREADS)
        return;
    if (pos > *n)
        pos = *n;
    for (i = *n; i > pos; i--)
        arr[i] = arr[i - 1];
    arr[pos] = tid;
    (*n)++;
}

static void q_remove(int *arr, int *n, int tid)
{
    int i;
    for (i = 0; i < *n; i++) {
        if (arr[i] == tid) {
            for (; i + 1 < *n; i++)
                arr[i] = arr[i + 1];
            (*n)--;
            return;
        }
    }
}

/* ------------------------------------------------------- ready ordering */

static void rq_remove(int tid)
{
    q_remove(g_ready, &g_ready_n, tid);
}

/* The ready queue holds every READY thread exactly once, in the order the
 * threads became READY. */
static void rq_push(int tid)
{
    rq_remove(tid);
    if (g_ready_n < K_MAX_THREADS)
        g_ready[g_ready_n++] = tid;
}

static int rq_pop(void)
{
    int tid;
    int i;
    if (g_ready_n == 0)
        return K_TID_NONE;
    tid = g_ready[0];
    for (i = 0; i + 1 < g_ready_n; i++)
        g_ready[i] = g_ready[i + 1];
    g_ready_n--;
    return tid;
}

/* -------------------------------------------------------- thread states */

static void wake_thread(int tid)
{
    g_threads[tid].state = K_READY;
    rq_push(tid);
}

static void block_thread(int tid)
{
    g_threads[tid].state = K_BLOCKED;
    rq_remove(tid);
}

/* Hand a free lock over to the longest waiting thread, if any. */
static void lock_handoff(int lid)
{
    k_lock_t *L = &g_locks[lid];
    int w;

    if (L->nwait == 0)
        return;
    w = L->waiters[0];
    q_remove(L->waiters, &L->nwait, w);
    L->owner = w;
    wake_thread(w);
}

/* ----------------------------------------------------------- life cycle */

void k_init(void)
{
    memset(g_threads, 0, sizeof g_threads);
    memset(g_locks, 0, sizeof g_locks);
    memset(g_conds, 0, sizeof g_conds);
    g_ready_n = 0;
    g_current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int slot = -1;
    int i;
    k_thread_t *T;

    if (fn == NULL)
        return K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_UNUSED) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        for (i = 0; i < K_MAX_THREADS; i++) {
            if (g_threads[i].state == K_EXITED) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0)
        return K_TID_NONE;

    T = &g_threads[slot];
    T->fn = fn;
    T->arg = arg;
    T->pending = PEND_NONE;
    T->pa = 0;
    T->pb = 0;
    T->join_notified = 0;
    T->njoin = 0;
    wake_thread(slot);
    return slot;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return g_threads[tid].state;
}

int k_current(void)
{
    return g_current;
}

int k_run(int max_steps)
{
    int steps = 0;

    if (max_steps < 0)
        return -1;

    while (steps < max_steps) {
        int tid = rq_pop();
        k_thread_t *T;

        if (tid == K_TID_NONE)
            break;

        T = &g_threads[tid];
        T->state = K_READY;
        g_current = tid;
        T->fn(T->arg);
        g_current = K_TID_NONE;
        steps++;

        T = &g_threads[tid];
        if (T->state == K_READY)
            rq_push(tid);
        else
            rq_remove(tid);
    }
    return steps;
}

void k_yield(void)
{
    if (g_current == K_TID_NONE)
        return;
    rq_push(g_current);
}

void k_exit(void)
{
    int tid = g_current;
    k_thread_t *T;
    int i;

    if (tid == K_TID_NONE)
        return;

    T = &g_threads[tid];

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used)
            continue;
        if (g_locks[i].owner == tid) {
            g_locks[i].owner = K_TID_NONE;
            lock_handoff(i);
        }
        q_remove(g_locks[i].waiters, &g_locks[i].nwait, tid);
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (g_conds[i].used)
            q_remove(g_conds[i].waiters, &g_conds[i].nwait, tid);
    }

    T->state = K_EXITED;
    T->pending = PEND_NONE;
    rq_remove(tid);

    while (T->njoin > 0) {
        int w = T->joiners[--T->njoin];
        g_threads[w].join_notified = 1;
        wake_thread(w);
    }
}

int k_join(int tid)
{
    int cur = g_current;
    k_thread_t *T;
    k_thread_t *C;

    if (cur == K_TID_NONE)
        return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;
    if (tid == cur)
        return -K_EINVAL;

    T = &g_threads[tid];
    if (T->state == K_UNUSED)
        return -K_EINVAL;

    C = &g_threads[cur];
    if (C->pending == PEND_JOIN && C->pa == tid) {
        if (C->join_notified || T->state == K_EXITED) {
            C->pending = PEND_NONE;
            C->join_notified = 0;
            q_remove(T->joiners, &T->njoin, cur);
            return 0;
        }
        block_thread(cur);
        return K_PENDING;
    }

    if (T->state == K_EXITED)
        return 0;

    C->pending = PEND_JOIN;
    C->pa = tid;
    C->pb = 0;
    C->join_notified = 0;
    q_push_back(T->joiners, &T->njoin, cur);
    block_thread(cur);
    return K_PENDING;
}

/* ------------------------------------------------------------- locks */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].nwait = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int cur = g_current;
    k_lock_t *L;
    k_thread_t *C;

    if (cur == K_TID_NONE)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return -K_EINVAL;

    L = &g_locks[lock];
    C = &g_threads[cur];

    if (C->pending == PEND_LOCK && C->pa == lock) {
        if (L->owner == cur) {
            C->pending = PEND_NONE;
            return 0;
        }
        if (L->owner == K_TID_NONE &&
            (L->nwait == 0 || L->waiters[0] == cur)) {
            L->owner = cur;
            q_remove(L->waiters, &L->nwait, cur);
            C->pending = PEND_NONE;
            return 0;
        }
        if (L->owner != K_TID_NONE)
            q_push_back(L->waiters, &L->nwait, cur);
        block_thread(cur);
        return K_PENDING;
    }

    if (L->owner == K_TID_NONE) {
        L->owner = cur;
        C->pending = PEND_NONE;
        return 0;
    }

    C->pending = PEND_LOCK;
    C->pa = lock;
    C->pb = 0;
    q_push_back(L->waiters, &L->nwait, cur);
    block_thread(cur);
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int cur = g_current;

    if (cur == K_TID_NONE)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return -K_EINVAL;
    if (g_locks[lock].owner != cur)
        return -K_EPERM;

    g_locks[lock].owner = K_TID_NONE;
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    k_lock_t *L;

    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return -K_EINVAL;

    L = &g_locks[lock];
    if (L->owner != K_TID_NONE || L->nwait > 0)
        return -K_EBUSY;

    L->used = 0;
    L->owner = K_TID_NONE;
    L->nwait = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return K_TID_NONE;
    return g_locks[lock].owner;
}

/* --------------------------------------------------- condition variables */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].nwait = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int cur = g_current;
    k_cond_t *C;
    k_lock_t *L;
    k_thread_t *T;

    if (cur == K_TID_NONE)
        return -K_EINVAL;
    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return -K_EINVAL;

    C = &g_conds[cond];
    L = &g_locks[lock];
    T = &g_threads[cur];

    if (T->pending == PEND_COND && T->pa == cond && T->pb == lock) {
        if (L->owner == cur) {
            T->pending = PEND_NONE;
            return 0;
        }
        if (L->owner == K_TID_NONE &&
            (L->nwait == 0 || L->waiters[0] == cur)) {
            L->owner = cur;
            q_remove(L->waiters, &L->nwait, cur);
            T->pending = PEND_NONE;
            return 0;
        }
        block_thread(cur);
        return K_PENDING;
    }

    if (L->owner != cur)
        return -K_EINVAL;

    /* Release the lock, then park on the condition. */
    L->owner = K_TID_NONE;
    lock_handoff(lock);

    q_push_back(C->waiters, &C->nwait, cur);
    T->pending = PEND_COND;
    T->pa = cond;
    T->pb = lock;
    block_thread(cur);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int w;
    int lid;

    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used)
        return -K_EINVAL;
    if (g_conds[cond].nwait == 0)
        return 0;

    w = g_conds[cond].waiters[0];
    q_remove(g_conds[cond].waiters, &g_conds[cond].nwait, w);

    lid = g_threads[w].pb;
    if (lid >= 0 && lid < K_MAX_LOCKS && g_locks[lid].used)
        q_push_front(g_locks[lid].waiters, &g_locks[lid].nwait, w);

    wake_thread(w);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int list[K_MAX_THREADS];
    int seen[K_MAX_LOCKS];
    int n;
    int i;

    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used)
        return -K_EINVAL;

    n = g_conds[cond].nwait;
    for (i = 0; i < n; i++)
        list[i] = g_conds[cond].waiters[i];
    g_conds[cond].nwait = 0;

    for (i = 0; i < K_MAX_LOCKS; i++)
        seen[i] = 0;

    for (i = 0; i < n; i++) {
        int w = list[i];
        int lid = g_threads[w].pb;

        if (lid >= 0 && lid < K_MAX_LOCKS && g_locks[lid].used) {
            q_insert_at(g_locks[lid].waiters, &g_locks[lid].nwait, w, seen[lid]);
            seen[lid]++;
        }
        wake_thread(w);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used)
        return -K_EINVAL;
    if (g_conds[cond].nwait > 0)
        return -K_EBUSY;
    g_conds[cond].used = 0;
    g_conds[cond].nwait = 0;
    return 0;
}
