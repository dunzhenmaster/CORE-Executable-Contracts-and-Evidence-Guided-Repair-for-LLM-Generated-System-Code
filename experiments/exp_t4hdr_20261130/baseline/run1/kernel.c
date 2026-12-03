/*
 * Deterministic cooperative kernel.
 *
 * All state lives in fixed tables.  There is no real concurrency: k_run()
 * invokes one READY thread function per step.  Blocking calls leave the
 * calling thread BLOCKED and return K_PENDING; the thread function is expected
 * to return immediately and will be invoked again once the operation has been
 * completed by the kernel (the retried call then returns 0).
 */

#include "kernel.h"

/* What a blocked thread is waiting for. */
#define OP_NONE 0
#define OP_LOCK 1
#define OP_COND 2
#define OP_JOIN 3

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    unsigned long long ticket; /* READY age: smaller ticket == older */
    int wait_next;             /* next tid in a lock/cond wait queue */
    int pending_op;            /* OP_* of the last blocking call */
    int pending_obj;           /* lock handle, cond handle, or joined tid */
    int pending_lock;          /* lock associated with an OP_COND wait */
    int pending_done;          /* the pending call has completed; retry returns 0 */
} k_thread;

typedef struct {
    int used;
    int owner;                 /* tid, or K_TID_NONE */
    int wait_head;
    int wait_tail;
} k_lock;

typedef struct {
    int used;
    int wait_head;
    int wait_tail;
} k_cond;

static k_thread g_threads[K_MAX_THREADS];
static k_lock g_locks[K_MAX_LOCKS];
static k_cond g_conds[K_MAX_CONDS];
static unsigned long long g_next_ticket;
static int g_current;

/* ------------------------------------------------------------------ */
/* Wait-queue helpers (singly linked through thread->wait_next)        */
/* ------------------------------------------------------------------ */

static void q_push_back(int *head, int *tail, int tid)
{
    g_threads[tid].wait_next = K_TID_NONE;
    if (*tail == K_TID_NONE) {
        *head = tid;
        *tail = tid;
    } else {
        g_threads[*tail].wait_next = tid;
        *tail = tid;
    }
}

static void q_push_front(int *head, int *tail, int tid)
{
    g_threads[tid].wait_next = *head;
    *head = tid;
    if (*tail == K_TID_NONE)
        *tail = tid;
}

static int q_pop_front(int *head, int *tail)
{
    int tid = *head;

    if (tid == K_TID_NONE)
        return K_TID_NONE;
    *head = g_threads[tid].wait_next;
    g_threads[tid].wait_next = K_TID_NONE;
    if (*head == K_TID_NONE)
        *tail = K_TID_NONE;
    return tid;
}

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static void clear_pending(k_thread *t)
{
    t->pending_op = OP_NONE;
    t->pending_obj = K_TID_NONE;
    t->pending_lock = K_HANDLE_NONE;
    t->pending_done = 0;
}

static void set_ready(int tid)
{
    g_threads[tid].state = K_READY;
    g_threads[tid].ticket = g_next_ticket++;
}

static int lock_valid(int lid)
{
    return lid >= 0 && lid < K_MAX_LOCKS && g_locks[lid].used;
}

static int cond_valid(int cid)
{
    return cid >= 0 && cid < K_MAX_CONDS && g_conds[cid].used;
}

/* Hand a free lock to its longest-waiting queued thread, if any. */
static void grant_if_free(int lid)
{
    int tid;

    if (!lock_valid(lid))
        return;
    if (g_locks[lid].owner != K_TID_NONE)
        return;
    tid = q_pop_front(&g_locks[lid].wait_head, &g_locks[lid].wait_tail);
    if (tid == K_TID_NONE)
        return;
    g_locks[lid].owner = tid;
    g_threads[tid].pending_done = 1;
    set_ready(tid);
}

/* Oldest READY thread; ties by lower tid. */
static int pick_ready(void)
{
    int best = K_TID_NONE;
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state != K_READY)
            continue;
        if (best == K_TID_NONE ||
            g_threads[i].ticket < g_threads[best].ticket ||
            (g_threads[i].ticket == g_threads[best].ticket && i < best))
            best = i;
    }
    return best;
}

/* ------------------------------------------------------------------ */
/* Kernel lifecycle                                                    */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        k_thread *t = &g_threads[i];
        t->fn = NULL;
        t->arg = NULL;
        t->state = K_UNUSED;
        t->ticket = 0;
        t->wait_next = K_TID_NONE;
        clear_pending(t);
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].wait_head = K_TID_NONE;
        g_locks[i].wait_tail = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].wait_head = K_TID_NONE;
        g_conds[i].wait_tail = K_TID_NONE;
    }
    g_next_ticket = 0;
    g_current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == NULL)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        k_thread *t = &g_threads[i];

        if (t->state != K_UNUSED && t->state != K_EXITED)
            continue;
        t->fn = fn;
        t->arg = arg;
        t->wait_next = K_TID_NONE;
        clear_pending(t);
        set_ready(i);
        return i;
    }
    return K_TID_NONE;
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
    if (g_current != K_TID_NONE) /* not reentrant: ignore nested calls */
        return 0;
    while (steps < max_steps) {
        int tid = pick_ready();

        if (tid == K_TID_NONE)
            break;
        g_current = tid;
        g_threads[tid].fn(g_threads[tid].arg);
        g_current = K_TID_NONE;
        steps++;
        /* Returning from the function puts a still-READY thread at the back. */
        if (g_threads[tid].state == K_READY)
            g_threads[tid].ticket = g_next_ticket++;
    }
    return steps;
}

void k_yield(void)
{
    if (g_current == K_TID_NONE)
        return;
    if (g_threads[g_current].state != K_READY)
        return;
    g_threads[g_current].ticket = g_next_ticket++;
}

void k_exit(void)
{
    int tid = g_current;
    int i;

    if (tid == K_TID_NONE)
        return;
    if (g_threads[tid].state == K_EXITED)
        return;
    g_threads[tid].state = K_EXITED;
    clear_pending(&g_threads[tid]);
    for (i = 0; i < K_MAX_THREADS; i++) {
        k_thread *u = &g_threads[i];

        if (u->state != K_BLOCKED)
            continue;
        if (u->pending_op != OP_JOIN || u->pending_obj != tid)
            continue;
        u->pending_done = 1;
        set_ready(i);
    }
}

int k_join(int tid)
{
    int me = g_current;
    k_thread *t;

    if (me == K_TID_NONE)
        return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;
    if (tid == me)
        return -K_EINVAL;
    if (g_threads[tid].state == K_UNUSED)
        return -K_EINVAL;

    t = &g_threads[me];
    if (t->pending_op == OP_JOIN && t->pending_obj == tid && t->pending_done) {
        clear_pending(t);
        return 0;
    }
    clear_pending(t); /* stale bookkeeping from an unrelated call */
    if (g_threads[tid].state == K_EXITED)
        return 0;

    t->pending_op = OP_JOIN;
    t->pending_obj = tid;
    t->pending_lock = K_HANDLE_NONE;
    t->pending_done = 0;
    t->state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* Locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (g_locks[i].used)
            continue;
        g_locks[i].used = 1;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].wait_head = K_TID_NONE;
        g_locks[i].wait_tail = K_TID_NONE;
        return i;
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lid)
{
    int me = g_current;
    k_thread *t;

    if (me == K_TID_NONE)
        return -K_EINVAL;
    if (!lock_valid(lid))
        return -K_EINVAL;

    t = &g_threads[me];
    if (t->pending_op == OP_LOCK && t->pending_obj == lid && t->pending_done) {
        /* The kernel already handed this lock to us. */
        clear_pending(t);
        return 0;
    }
    clear_pending(t); /* stale bookkeeping */

    if (g_locks[lid].owner == me)
        return 0; /* already owned */
    if (g_locks[lid].owner == K_TID_NONE) {
        g_locks[lid].owner = me;
        return 0;
    }

    q_push_back(&g_locks[lid].wait_head, &g_locks[lid].wait_tail, me);
    t->pending_op = OP_LOCK;
    t->pending_obj = lid;
    t->pending_lock = K_HANDLE_NONE;
    t->pending_done = 0;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lid)
{
    int me = g_current;

    if (!lock_valid(lid))
        return -K_EINVAL;
    if (me == K_TID_NONE)
        return -K_EINVAL;
    if (g_locks[lid].owner != me)
        return -K_EPERM;

    g_locks[lid].owner = K_TID_NONE;
    grant_if_free(lid);
    return 0;
}

int k_lock_destroy(int lid)
{
    if (!lock_valid(lid))
        return -K_EINVAL;
    if (g_locks[lid].owner != K_TID_NONE || g_locks[lid].wait_head != K_TID_NONE)
        return -K_EBUSY;
    g_locks[lid].used = 0;
    g_locks[lid].wait_head = K_TID_NONE;
    g_locks[lid].wait_tail = K_TID_NONE;
    return 0;
}

int k_lock_owner(int lid)
{
    if (!lock_valid(lid))
        return K_TID_NONE;
    return g_locks[lid].owner;
}

/* ------------------------------------------------------------------ */
/* Condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (g_conds[i].used)
            continue;
        g_conds[i].used = 1;
        g_conds[i].wait_head = K_TID_NONE;
        g_conds[i].wait_tail = K_TID_NONE;
        return i;
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cid, int lid)
{
    int me = g_current;
    k_thread *t;

    if (me == K_TID_NONE)
        return -K_EINVAL;
    if (!cond_valid(cid) || !lock_valid(lid))
        return -K_EINVAL;

    t = &g_threads[me];
    if (t->pending_op == OP_COND && t->pending_obj == cid &&
        t->pending_lock == lid && t->pending_done) {
        /* Woken and the lock is owned again. */
        clear_pending(t);
        return 0;
    }
    clear_pending(t); /* stale bookkeeping */

    if (g_locks[lid].owner != me)
        return -K_EINVAL;

    /* Release the lock (possibly handing it to a queued waiter), then block. */
    g_locks[lid].owner = K_TID_NONE;
    grant_if_free(lid);

    q_push_back(&g_conds[cid].wait_head, &g_conds[cid].wait_tail, me);
    t->pending_op = OP_COND;
    t->pending_obj = cid;
    t->pending_lock = lid;
    t->pending_done = 0;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cid)
{
    int tid;
    int lid;

    if (!cond_valid(cid))
        return 0; /* no error path documented for signal */

    tid = q_pop_front(&g_conds[cid].wait_head, &g_conds[cid].wait_tail);
    if (tid == K_TID_NONE)
        return 0;

    lid = g_threads[tid].pending_lock;
    if (!lock_valid(lid))
        return 0; /* waiter's lock is gone; leave it blocked */

    /* Jump ahead of threads that merely queued on the lock. */
    q_push_front(&g_locks[lid].wait_head, &g_locks[lid].wait_tail, tid);
    grant_if_free(lid);
    return 0;
}

int k_cond_broadcast(int cid)
{
    int victims[K_MAX_THREADS];
    int n = 0;
    int tid;
    int i;

    if (!cond_valid(cid))
        return 0;

    while ((tid = q_pop_front(&g_conds[cid].wait_head,
                              &g_conds[cid].wait_tail)) != K_TID_NONE) {
        if (n < K_MAX_THREADS)
            victims[n++] = tid;
    }

    /* Prepend in reverse so each lock queue keeps the waiters' FIFO order. */
    for (i = n - 1; i >= 0; i--) {
        int lid = g_threads[victims[i]].pending_lock;

        if (!lock_valid(lid))
            continue;
        q_push_front(&g_locks[lid].wait_head, &g_locks[lid].wait_tail,
                     victims[i]);
    }
    /* Any lock that is free now goes to its front waiter. */
    for (i = 0; i < n; i++) {
        int lid = g_threads[victims[i]].pending_lock;

        if (lock_valid(lid))
            grant_if_free(lid);
    }
    return 0;
}

int k_cond_destroy(int cid)
{
    if (!cond_valid(cid))
        return -K_EINVAL;
    if (g_conds[cid].wait_head != K_TID_NONE)
        return -K_EBUSY;
    g_conds[cid].used = 0;
    g_conds[cid].wait_head = K_TID_NONE;
    g_conds[cid].wait_tail = K_TID_NONE;
    return 0;
}
