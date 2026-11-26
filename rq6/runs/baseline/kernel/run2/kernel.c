/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in fixed tables owned by this module. No allocation,
 * threads, signals, atomics, barriers or file-system access.
 */

#include "kernel.h"

enum {
    OP_NONE = 0,
    OP_LOCK,
    OP_COND,
    OP_JOIN
};

typedef struct {
    int state;              /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;
    unsigned long seq;      /* readiness age; smaller == READY longer */
    int pending_op;         /* blocking call currently in progress */
    int pending_lock;
    int pending_cond;
    int pending_join;
    int join_done;          /* set when the joined thread has exited */
    int joiners[K_MAX_THREADS];
    int njoiners;
} k_thread_t;

typedef struct {
    int used;
    int owner;              /* tid or K_TID_NONE */
    int queue[K_MAX_THREADS];
    int nqueue;
} k_lock_t;

typedef struct {
    int used;
    int queue[K_MAX_THREADS];
    int nqueue;
} k_cond_t;

static k_thread_t g_threads[K_MAX_THREADS];
static k_lock_t   g_locks[K_MAX_LOCKS];
static k_cond_t   g_conds[K_MAX_CONDS];
static unsigned long g_seq;
static int g_current = K_TID_NONE;

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static void thread_make_ready(int tid)
{
    g_threads[tid].state = K_READY;
    g_threads[tid].seq = ++g_seq;
}

static int lock_valid(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && g_locks[h].used;
}

static int cond_valid(int h)
{
    return h >= 0 && h < K_MAX_CONDS && g_conds[h].used;
}

static int queue_pop_front(int *q, int *n)
{
    int v = q[0];
    int i;
    for (i = 1; i < *n; i++)
        q[i - 1] = q[i];
    (*n)--;
    return v;
}

/* Insert tid at position pos of the lock's FIFO queue. */
static void lock_queue_insert(k_lock_t *L, int tid, int pos)
{
    int i;
    for (i = L->nqueue; i > pos; i--)
        L->queue[i] = L->queue[i - 1];
    L->queue[pos] = tid;
    L->nqueue++;
}

/*
 * Drop ownership of lock li and hand it directly to the longest-waiting
 * queued thread, if any; otherwise the lock becomes free.
 */
static void lock_pass_on(int li)
{
    k_lock_t *L = &g_locks[li];

    while (L->nqueue > 0) {
        int w = queue_pop_front(L->queue, &L->nqueue);
        if (g_threads[w].state == K_BLOCKED) {
            L->owner = w;
            thread_make_ready(w);
            return;
        }
    }
    L->owner = K_TID_NONE;
}

/* Pop the longest-waiting live cond waiter, discarding stale entries. */
static int cond_pop_waiter(k_cond_t *C)
{
    while (C->nqueue > 0) {
        int w = queue_pop_front(C->queue, &C->nqueue);
        k_thread_t *t = &g_threads[w];
        if (t->state == K_BLOCKED && t->pending_op == OP_COND)
            return w;
    }
    return K_TID_NONE;
}

/* Longest-READY thread; ties resolved towards the lower tid. */
static int pick_ready(void)
{
    int best = K_TID_NONE;
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state != K_READY)
            continue;
        if (best == K_TID_NONE || g_threads[i].seq < g_threads[best].seq)
            best = i;
    }
    return best;
}

/* ------------------------------------------------------------------ */
/* Kernel lifecycle and scheduling                                     */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        k_thread_t *t = &g_threads[i];
        t->state = K_UNUSED;
        t->fn = NULL;
        t->arg = NULL;
        t->seq = 0;
        t->pending_op = OP_NONE;
        t->pending_lock = K_HANDLE_NONE;
        t->pending_cond = K_HANDLE_NONE;
        t->pending_join = K_TID_NONE;
        t->join_done = 0;
        t->njoiners = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].nqueue = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].nqueue = 0;
    }
    g_seq = 0;
    g_current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int tid = K_TID_NONE;
    int i;

    if (fn == NULL)
        return K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_UNUSED || g_threads[i].state == K_EXITED) {
            tid = i;
            break;
        }
    }
    if (tid == K_TID_NONE)
        return K_TID_NONE;

    {
        k_thread_t *t = &g_threads[tid];
        t->state = K_READY;
        t->fn = fn;
        t->arg = arg;
        t->pending_op = OP_NONE;
        t->pending_lock = K_HANDLE_NONE;
        t->pending_cond = K_HANDLE_NONE;
        t->pending_join = K_TID_NONE;
        t->join_done = 0;
        t->njoiners = 0;
        t->seq = ++g_seq;
    }
    return tid;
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
    int executed = 0;

    if (max_steps < 0)
        return -1;

    while (executed < max_steps) {
        int tid = pick_ready();
        k_thread_t *t;

        if (tid == K_TID_NONE)
            break;

        t = &g_threads[tid];
        g_current = tid;
        t->fn(t->arg);
        g_current = K_TID_NONE;

        /* Returning from the thread function puts it at the back. */
        if (t->state == K_READY)
            t->seq = ++g_seq;

        executed++;
    }
    return executed;
}

void k_yield(void)
{
    if (g_current == K_TID_NONE)
        return;
    if (g_threads[g_current].state == K_READY)
        g_threads[g_current].seq = ++g_seq;
}

void k_exit(void)
{
    int me = g_current;
    k_thread_t *t;
    int i;

    if (me == K_TID_NONE)
        return;

    t = &g_threads[me];
    t->state = K_EXITED;
    t->pending_op = OP_NONE;

    for (i = 0; i < t->njoiners; i++) {
        int j = t->joiners[i];
        if (g_threads[j].state == K_BLOCKED &&
            g_threads[j].pending_op == OP_JOIN) {
            g_threads[j].join_done = 1;
            thread_make_ready(j);
        }
    }
    t->njoiners = 0;
}

int k_join(int tid)
{
    k_thread_t *me;
    k_thread_t *tgt;

    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;
    if (g_threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (g_current == K_TID_NONE)
        return -K_EINVAL;
    if (tid == g_current)
        return -K_EINVAL;

    me = &g_threads[g_current];

    /* Retry after the target exited (works even if the slot was reused). */
    if (me->pending_op == OP_JOIN && me->pending_join == tid &&
        me->join_done) {
        me->pending_op = OP_NONE;
        me->join_done = 0;
        return 0;
    }

    if (g_threads[tid].state == K_EXITED)
        return 0;

    tgt = &g_threads[tid];
    if (tgt->njoiners < K_MAX_THREADS)
        tgt->joiners[tgt->njoiners++] = g_current;

    me->pending_op = OP_JOIN;
    me->pending_join = tid;
    me->state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* Locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].nqueue = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    k_lock_t *L;
    k_thread_t *me;

    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_current == K_TID_NONE)
        return -K_EINVAL;

    L = &g_locks[lock];
    me = &g_threads[g_current];

    /* Retry of a previous blocking acquire. */
    if (me->pending_op == OP_LOCK && me->pending_lock == lock) {
        if (L->owner == g_current) {
            me->pending_op = OP_NONE;
            return 0;
        }
        me->state = K_BLOCKED;
        return K_PENDING;
    }

    if (L->owner == g_current)
        return 0; /* already owned */

    if (L->owner == K_TID_NONE) {
        L->owner = g_current;
        return 0;
    }

    if (L->nqueue >= K_MAX_THREADS) {
        /* Cannot happen with K_MAX_THREADS distinct threads. */
        return -K_EBUSY;
    }

    L->queue[L->nqueue++] = g_current;
    me->pending_op = OP_LOCK;
    me->pending_lock = lock;
    me->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    k_lock_t *L;

    if (!lock_valid(lock))
        return -K_EINVAL;

    L = &g_locks[lock];
    if (g_current == K_TID_NONE || L->owner != g_current)
        return -K_EPERM;

    lock_pass_on(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    k_lock_t *L;

    if (!lock_valid(lock))
        return -K_EINVAL;

    L = &g_locks[lock];
    if (L->owner != K_TID_NONE || L->nqueue > 0)
        return -K_EBUSY;

    L->used = 0;
    L->nqueue = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return g_locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* Condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].nqueue = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    k_thread_t *me;
    k_lock_t *L;
    k_cond_t *C;

    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;
    if (g_current == K_TID_NONE)
        return -K_EINVAL;

    me = &g_threads[g_current];
    L = &g_locks[lock];
    C = &g_conds[cond];

    /* Retry of a previous wait: success once the lock has been regained. */
    if (me->pending_op == OP_COND && me->pending_cond == cond &&
        me->pending_lock == lock) {
        if (L->owner == g_current) {
            me->pending_op = OP_NONE;
            return 0;
        }
        me->state = K_BLOCKED;
        return K_PENDING;
    }

    if (L->owner != g_current)
        return -K_EINVAL;
    if (C->nqueue >= K_MAX_THREADS)
        return -K_EBUSY;

    C->queue[C->nqueue++] = g_current;
    me->pending_op = OP_COND;
    me->pending_cond = cond;
    me->pending_lock = lock;
    me->state = K_BLOCKED;

    /* Release the lock; a queued acquirer may take it over directly. */
    lock_pass_on(lock);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    k_cond_t *C;
    int w;
    int li;
    k_lock_t *L;

    if (!cond_valid(cond))
        return 0;

    C = &g_conds[cond];
    w = cond_pop_waiter(C);
    if (w == K_TID_NONE)
        return 0;

    li = g_threads[w].pending_lock;
    if (!lock_valid(li))
        return 0;

    L = &g_locks[li];
    if (L->nqueue >= K_MAX_THREADS)
        return 0;

    /* Front of that lock's queue. */
    lock_queue_insert(L, w, 0);
    if (L->owner == K_TID_NONE)
        lock_pass_on(li);
    return 0;
}

int k_cond_broadcast(int cond)
{
    k_cond_t *C;
    int inserted[K_MAX_LOCKS];
    int i;

    if (!cond_valid(cond))
        return 0;

    C = &g_conds[cond];
    if (C->nqueue == 0)
        return 0;

    for (i = 0; i < K_MAX_LOCKS; i++)
        inserted[i] = 0;

    while (C->nqueue > 0) {
        int w = cond_pop_waiter(C);
        int li;
        k_lock_t *L;

        if (w == K_TID_NONE)
            break;

        li = g_threads[w].pending_lock;
        if (!lock_valid(li))
            continue;

        L = &g_locks[li];
        if (L->nqueue >= K_MAX_THREADS)
            continue;

        /* Keep FIFO order among waiters that share the same lock. */
        lock_queue_insert(L, w, inserted[li]);
        inserted[li]++;
    }

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (inserted[i] > 0 && g_locks[i].owner == K_TID_NONE)
            lock_pass_on(i);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    k_cond_t *C;

    if (!cond_valid(cond))
        return -K_EINVAL;

    C = &g_conds[cond];
    if (C->nqueue > 0)
        return -K_EBUSY;

    C->used = 0;
    C->nqueue = 0;
    return 0;
}
