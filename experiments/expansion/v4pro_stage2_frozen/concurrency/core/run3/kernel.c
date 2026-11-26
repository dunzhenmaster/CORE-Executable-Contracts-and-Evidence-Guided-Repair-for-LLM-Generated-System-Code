#include "kernel.h"

/*
 * Deterministic cooperative kernel: no real concurrency, no threads, no
 * signals, no system allocator.  All bookkeeping lives in fixed tables and
 * in statics owned by this module.  The caller drives the system with
 * k_run(max_steps); one step invokes one READY thread's function once.
 */

typedef struct thread {
    k_thread_fn fn;
    void       *arg;
    int         state;                    /* K_UNUSED/K_READY/K_BLOCKED/K_EXITED */

    int         in_ready;                 /* currently linked into READY queue */
    int         ready_prev, ready_next;   /* READY queue linkage */

    /* Linkage in the object queue (lock / cond / join) the thread currently
     * sits in; both are -1 when the thread is in no object queue. */
    int         q_prev, q_next;

    int         wait_lock;                /* lock waited for while on a cond queue */
    int         wait_cond;                /* cond waited on (matched at retry) */
    int         cond_signalled;           /* moved off a cond queue; retry returns 0 */

    int         join_head, join_tail;     /* threads blocked in k_join(this tid) */
} thread_t;

typedef struct lock {
    int used;
    int owner;                            /* tid, or K_TID_NONE */
    int q_head, q_tail;                   /* FIFO acquire waiters */
} lock_t;

typedef struct cond {
    int used;
    int q_head, q_tail;                   /* FIFO waiters */
} cond_t;

static thread_t g_threads[K_MAX_THREADS];
static lock_t   g_locks[K_MAX_LOCKS];
static cond_t   g_conds[K_MAX_CONDS];

static int g_ready_head = -1;
static int g_ready_tail = -1;
static int g_in_step = 0;
static int g_current = K_TID_NONE;

/* ---------------- READY queue (per-thread ready_* links) ---------------- */

static void ready_push(int tid)
{
    thread_t *t = &g_threads[tid];
    t->ready_prev = g_ready_tail;
    t->ready_next = -1;
    if (g_ready_tail == -1)
        g_ready_head = tid;
    else
        g_threads[g_ready_tail].ready_next = tid;
    g_ready_tail = tid;
    t->in_ready = 1;
}

static int ready_pop(void)
{
    int tid = g_ready_head;
    if (tid == -1)
        return -1;
    g_ready_head = g_threads[tid].ready_next;
    if (g_ready_head == -1)
        g_ready_tail = -1;
    else
        g_threads[g_ready_head].ready_prev = -1;
    g_threads[tid].ready_prev = -1;
    g_threads[tid].ready_next = -1;
    g_threads[tid].in_ready = 0;
    return tid;
}

static void ready_remove(int tid)
{
    thread_t *t = &g_threads[tid];
    if (t->ready_prev == -1)
        g_ready_head = t->ready_next;
    else
        g_threads[t->ready_prev].ready_next = t->ready_next;
    if (t->ready_next == -1)
        g_ready_tail = t->ready_prev;
    else
        g_threads[t->ready_next].ready_prev = t->ready_prev;
    t->ready_prev = -1;
    t->ready_next = -1;
    t->in_ready = 0;
}

/* ---------------- object queues (per-thread q_* links) ---------------- */

static void q_push_back(int *head, int *tail, int tid)
{
    thread_t *t = &g_threads[tid];
    t->q_prev = *tail;
    t->q_next = -1;
    if (*tail == -1)
        *head = tid;
    else
        g_threads[*tail].q_next = tid;
    *tail = tid;
}

static void q_push_front(int *head, int *tail, int tid)
{
    thread_t *t = &g_threads[tid];
    t->q_prev = -1;
    t->q_next = *head;
    if (*head == -1)
        *tail = tid;
    else
        g_threads[*head].q_prev = tid;
    *head = tid;
}

static int q_pop_front(int *head, int *tail)
{
    int tid = *head;
    if (tid == -1)
        return -1;
    *head = g_threads[tid].q_next;
    if (*head == -1)
        *tail = -1;
    else
        g_threads[*head].q_prev = -1;
    g_threads[tid].q_prev = -1;
    g_threads[tid].q_next = -1;
    return tid;
}

static void wake_ready(int tid)
{
    g_threads[tid].state = K_READY;
    ready_push(tid);
}

/* ------------------------------- threads ------------------------------- */

void k_init(void)
{
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_threads[i].state = K_UNUSED;
        g_threads[i].in_ready = 0;
        g_threads[i].ready_prev = -1;
        g_threads[i].ready_next = -1;
        g_threads[i].q_prev = -1;
        g_threads[i].q_next = -1;
        g_threads[i].wait_lock = -1;
        g_threads[i].wait_cond = -1;
        g_threads[i].cond_signalled = 0;
        g_threads[i].join_head = -1;
        g_threads[i].join_tail = -1;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].q_head = -1;
        g_locks[i].q_tail = -1;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].q_head = -1;
        g_conds[i].q_tail = -1;
    }
    g_ready_head = -1;
    g_ready_tail = -1;
    g_in_step = 0;
    g_current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;
    if (fn == NULL)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_UNUSED ||
            g_threads[i].state == K_EXITED) {
            thread_t *t = &g_threads[i];
            t->fn = fn;
            t->arg = arg;
            t->state = K_READY;
            t->in_ready = 0;
            t->ready_prev = -1;
            t->ready_next = -1;
            t->q_prev = -1;
            t->q_next = -1;
            t->wait_lock = -1;
            t->wait_cond = -1;
            t->cond_signalled = 0;
            t->join_head = -1;
            t->join_tail = -1;
            ready_push(i);
            return i;
        }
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
    while (steps < max_steps && g_ready_head != -1) {
        int tid = ready_pop();
        g_in_step = 1;
        g_current = tid;
        g_threads[tid].fn(g_threads[tid].arg);
        g_current = K_TID_NONE;
        g_in_step = 0;
        if (g_threads[tid].state == K_READY && !g_threads[tid].in_ready)
            ready_push(tid);
        steps++;
    }
    return steps;
}

void k_yield(void)
{
    int tid;
    if (!g_in_step)
        return;
    tid = g_current;
    if (g_threads[tid].state != K_READY)
        return;
    if (g_threads[tid].in_ready)
        ready_remove(tid);
    ready_push(tid);
}

void k_exit(void)
{
    int tid;
    if (!g_in_step)
        return;
    tid = g_current;
    if (g_threads[tid].state == K_EXITED)
        return;
    if (g_threads[tid].in_ready)
        ready_remove(tid);
    g_threads[tid].state = K_EXITED;
    /* Wake every thread blocked in k_join(tid), in join-entry order. */
    while (g_threads[tid].join_head != -1) {
        int j = q_pop_front(&g_threads[tid].join_head,
                            &g_threads[tid].join_tail);
        wake_ready(j);
    }
}

int k_join(int tid)
{
    thread_t *me;
    thread_t *target;
    if (!g_in_step)
        return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;
    if (tid == g_current)
        return -K_EINVAL;
    me = &g_threads[g_current];
    if (me->state != K_READY || me->q_prev != -1 || me->q_next != -1)
        return K_PENDING;
    target = &g_threads[tid];
    if (target->state == K_EXITED)
        return 0;
    if (target->state == K_UNUSED)
        return -K_EINVAL;
    if (me->in_ready)
        ready_remove(g_current);
    q_push_back(&target->join_head, &target->join_tail, g_current);
    me->state = K_BLOCKED;
    return K_PENDING;
}

/* -------------------------------- locks -------------------------------- */

int k_lock_create(void)
{
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].q_head = -1;
            g_locks[i].q_tail = -1;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    thread_t *me;
    if (!g_in_step)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return -K_EINVAL;
    me = &g_threads[g_current];
    if (g_locks[lock].owner == g_current)
        return 0;                         /* retry after handoff: completed */
    if (me->state != K_READY || me->q_prev != -1 || me->q_next != -1)
        return K_PENDING;                 /* already blocked; never re-queue */
    if (g_locks[lock].owner == K_TID_NONE) {
        g_locks[lock].owner = g_current;
        return 0;
    }
    if (me->in_ready)
        ready_remove(g_current);
    q_push_back(&g_locks[lock].q_head, &g_locks[lock].q_tail, g_current);
    me->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int next;
    if (!g_in_step)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return -K_EINVAL;
    if (g_locks[lock].owner != g_current)
        return -K_EPERM;                  /* state unchanged */
    next = q_pop_front(&g_locks[lock].q_head, &g_locks[lock].q_tail);
    if (next != -1) {
        /* Hand ownership straight to the longest-waiting waiter. */
        g_locks[lock].owner = next;
        wake_ready(next);
    } else {
        g_locks[lock].owner = K_TID_NONE;
    }
    return 0;
}

int k_lock_destroy(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return -K_EINVAL;
    if (g_locks[lock].owner != K_TID_NONE || g_locks[lock].q_head != -1)
        return -K_EBUSY;                  /* state unchanged */
    g_locks[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return K_TID_NONE;
    return g_locks[lock].owner;
}

/* --------------------------- condition variables --------------------------- */

int k_cond_create(void)
{
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].q_head = -1;
            g_conds[i].q_tail = -1;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    thread_t *me;
    int next;
    if (!g_in_step)
        return -K_EINVAL;
    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return -K_EINVAL;
    me = &g_threads[g_current];
    if (me->cond_signalled && me->wait_cond == cond &&
        g_locks[lock].owner == g_current) {
        /* Signalled, re-acquired the lock: the retried wait completes. */
        me->cond_signalled = 0;
        me->wait_cond = -1;
        me->wait_lock = -1;
        return 0;
    }
    if (me->state != K_READY || me->q_prev != -1 || me->q_next != -1)
        return K_PENDING;
    if (g_locks[lock].owner != g_current)
        return -K_EINVAL;                 /* must hold the lock; state unchanged */
    if (me->in_ready)
        ready_remove(g_current);
    me->wait_lock = lock;
    me->wait_cond = cond;
    me->cond_signalled = 0;
    q_push_back(&g_conds[cond].q_head, &g_conds[cond].q_tail, g_current);
    me->state = K_BLOCKED;
    /* Release the lock per the release rule: hand it to its head waiter. */
    next = q_pop_front(&g_locks[lock].q_head, &g_locks[lock].q_tail);
    if (next != -1) {
        g_locks[lock].owner = next;
        wake_ready(next);
    } else {
        g_locks[lock].owner = K_TID_NONE;
    }
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int w;
    int lock;
    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used)
        return -K_EINVAL;
    w = q_pop_front(&g_conds[cond].q_head, &g_conds[cond].q_tail);
    if (w == -1)
        return 0;                         /* no waiter: nothing is remembered */
    lock = g_threads[w].wait_lock;
    g_threads[w].cond_signalled = 1;
    /* Move the longest-waiting waiter to the FRONT of its lock's queue. */
    q_push_front(&g_locks[lock].q_head, &g_locks[lock].q_tail, w);
    if (g_locks[lock].owner == K_TID_NONE) {
        /* Lock free: the head of the queue takes ownership immediately. */
        int head = q_pop_front(&g_locks[lock].q_head, &g_locks[lock].q_tail);
        g_locks[lock].owner = head;
        wake_ready(head);
    }
    /* Otherwise the waiter stays K_BLOCKED until handed the lock. */
    return 0;
}

int k_cond_broadcast(int cond)
{
    int waiters[K_MAX_THREADS];
    int n = 0;
    int i, w, lock;
    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used)
        return -K_EINVAL;
    while ((w = q_pop_front(&g_conds[cond].q_head, &g_conds[cond].q_tail)) != -1)
        waiters[n++] = w;
    if (n == 0)
        return 0;
    /* Move every waiter to the front of its lock's queue, keeping their
     * relative order: prepend in reverse FIFO order. */
    for (i = n - 1; i >= 0; i--) {
        w = waiters[i];
        lock = g_threads[w].wait_lock;
        g_threads[w].cond_signalled = 1;
        q_push_front(&g_locks[lock].q_head, &g_locks[lock].q_tail, w);
    }
    /* For each affected free lock, only the head acquires immediately. */
    for (i = 0; i < n; i++) {
        w = waiters[i];
        lock = g_threads[w].wait_lock;
        if (g_locks[lock].owner == K_TID_NONE &&
            g_locks[lock].q_head == w) {
            (void)q_pop_front(&g_locks[lock].q_head, &g_locks[lock].q_tail);
            g_locks[lock].owner = w;
            wake_ready(w);
        }
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used)
        return -K_EINVAL;
    if (g_conds[cond].q_head != -1)
        return -K_EBUSY;                  /* state unchanged */
    g_conds[cond].used = 0;
    return 0;
}
