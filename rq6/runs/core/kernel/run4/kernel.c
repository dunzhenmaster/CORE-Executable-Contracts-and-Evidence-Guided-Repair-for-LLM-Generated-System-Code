#include "kernel.h"

/* ------------------------------------------------------------------ */
/* Internal state                                                      */
/* ------------------------------------------------------------------ */

enum {
    WT_NONE = 0,
    WT_LOCK,
    WT_COND,
    WT_JOIN
};

typedef struct {
    int state;                  /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;
    unsigned long long ready_seq;
    int wait_type;              /* WT_* */
    int wait_obj;               /* lock handle, cond handle, or join target */
    int wait_lock;              /* lock associated with a condition wait */
    int qnext;                  /* next tid in a lock/cond/join queue */
    int join_head;              /* threads blocked in k_join(this tid) */
    int join_tail;
} kernel_thread;

typedef struct {
    int used;
    int owner;                  /* tid or K_TID_NONE */
    int head;                   /* FIFO of waiting tids */
    int tail;
} kernel_lock;

typedef struct {
    int used;
    int head;                   /* FIFO of waiting tids */
    int tail;
} kernel_cond;

static kernel_thread g_threads[K_MAX_THREADS];
static kernel_lock g_locks[K_MAX_LOCKS];
static kernel_cond g_conds[K_MAX_CONDS];

static int g_current = K_TID_NONE;
static unsigned long long g_seq = 0;

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static int valid_lock(int lock)
{
    return lock >= 0 && lock < K_MAX_LOCKS && g_locks[lock].used;
}

static int valid_cond(int cond)
{
    return cond >= 0 && cond < K_MAX_CONDS && g_conds[cond].used;
}

static void queue_push_tail(int *head, int *tail, int tid)
{
    g_threads[tid].qnext = K_TID_NONE;
    if (*tail == K_TID_NONE) {
        *head = tid;
        *tail = tid;
    } else {
        g_threads[*tail].qnext = tid;
        *tail = tid;
    }
}

static void queue_push_front(int *head, int *tail, int tid)
{
    g_threads[tid].qnext = *head;
    *head = tid;
    if (*tail == K_TID_NONE)
        *tail = tid;
}

static int queue_pop_head(int *head, int *tail)
{
    int tid = *head;
    if (tid == K_TID_NONE)
        return K_TID_NONE;
    *head = g_threads[tid].qnext;
    g_threads[tid].qnext = K_TID_NONE;
    if (*head == K_TID_NONE)
        *tail = K_TID_NONE;
    return tid;
}

static int queue_contains(int head, int tid)
{
    while (head != K_TID_NONE) {
        if (head == tid)
            return 1;
        head = g_threads[head].qnext;
    }
    return 0;
}

static void make_ready(int tid)
{
    kernel_thread *t = &g_threads[tid];

    if (t->state == K_BLOCKED) {
        t->state = K_READY;
        t->ready_seq = ++g_seq;
    }
    /* If it is already READY (e.g. a signalled condition waiter that was
     * placed in a lock queue), keep its existing age. */
}

/* Give the lock to the head waiter, if any.  The waiter becomes READY. */
static void handoff_lock(int lock)
{
    kernel_lock *l = &g_locks[lock];
    int tid;

    if (l->head == K_TID_NONE) {
        l->owner = K_TID_NONE;
        return;
    }

    tid = queue_pop_head(&l->head, &l->tail);
    l->owner = tid;
    make_ready(tid);
}

/* ------------------------------------------------------------------ */
/* Initialisation and threads                                          */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; ++i) {
        kernel_thread *t = &g_threads[i];
        t->state = K_UNUSED;
        t->fn = NULL;
        t->arg = NULL;
        t->ready_seq = 0;
        t->wait_type = WT_NONE;
        t->wait_obj = K_TID_NONE;
        t->wait_lock = K_TID_NONE;
        t->qnext = K_TID_NONE;
        t->join_head = K_TID_NONE;
        t->join_tail = K_TID_NONE;
    }

    for (i = 0; i < K_MAX_LOCKS; ++i) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].head = K_TID_NONE;
        g_locks[i].tail = K_TID_NONE;
    }

    for (i = 0; i < K_MAX_CONDS; ++i) {
        g_conds[i].used = 0;
        g_conds[i].head = K_TID_NONE;
        g_conds[i].tail = K_TID_NONE;
    }

    g_current = K_TID_NONE;
    g_seq = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;
    int slot = K_TID_NONE;

    if (fn == NULL)
        return K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; ++i) {
        if (g_threads[i].state == K_UNUSED ||
            g_threads[i].state == K_EXITED) {
            slot = i;
            break;
        }
    }

    if (slot == K_TID_NONE)
        return K_TID_NONE;

    {
        kernel_thread *t = &g_threads[slot];
        t->state = K_READY;
        t->fn = fn;
        t->arg = arg;
        t->ready_seq = ++g_seq;
        t->wait_type = WT_NONE;
        t->wait_obj = K_TID_NONE;
        t->wait_lock = K_TID_NONE;
        t->qnext = K_TID_NONE;
        t->join_head = K_TID_NONE;
        t->join_tail = K_TID_NONE;
    }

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

static int pick_ready(void)
{
    int best = K_TID_NONE;
    unsigned long long best_seq = 0;
    int i;

    for (i = 0; i < K_MAX_THREADS; ++i) {
        if (g_threads[i].state != K_READY)
            continue;
        if (best == K_TID_NONE || g_threads[i].ready_seq < best_seq) {
            best = i;
            best_seq = g_threads[i].ready_seq;
        }
    }
    return best;
}

int k_run(int max_steps)
{
    int steps = 0;

    if (max_steps < 0)
        return -1;

    while (steps < max_steps) {
        int tid = pick_ready();
        kernel_thread *t;

        if (tid == K_TID_NONE)
            break;

        t = &g_threads[tid];
        g_current = tid;

        t->fn(t->arg);

        g_current = K_TID_NONE;

        /* A thread that simply returns stays READY and goes to the back.
         * A thread that yielded already got a fresh sequence number; the
         * final return still does the same thing, which only matters if it
         * woke another thread after yielding. */
        if (t->state == K_READY)
            t->ready_seq = ++g_seq;

        ++steps;
    }

    return steps;
}

void k_yield(void)
{
    kernel_thread *t;

    if (g_current == K_TID_NONE)
        return;

    t = &g_threads[g_current];
    if (t->state != K_READY)
        return;

    t->ready_seq = ++g_seq;
}

void k_exit(void)
{
    kernel_thread *t;
    int tid;

    if (g_current == K_TID_NONE)
        return;

    t = &g_threads[g_current];
    if (t->state != K_READY)
        return;

    t->state = K_EXITED;

    /* Wake every thread blocked joining this one, in join order. */
    tid = t->join_head;
    t->join_head = K_TID_NONE;
    t->join_tail = K_TID_NONE;

    while (tid != K_TID_NONE) {
        int next = g_threads[tid].qnext;
        g_threads[tid].qnext = K_TID_NONE;
        make_ready(tid);
        tid = next;
    }
}

int k_join(int tid)
{
    kernel_thread *t;

    if (g_current == K_TID_NONE)
        return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS || tid == g_current)
        return -K_EINVAL;

    t = &g_threads[g_current];

    if (t->wait_type == WT_JOIN && t->wait_obj == tid) {
        /* The woken joiner is retried; the target has exited. */
        t->wait_type = WT_NONE;
        t->wait_obj = K_TID_NONE;
        return 0;
    }

    if (g_threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (g_threads[tid].state == K_EXITED)
        return 0;

    queue_push_tail(&g_threads[tid].join_head, &g_threads[tid].join_tail,
                    g_current);
    t->wait_type = WT_JOIN;
    t->wait_obj = tid;
    t->state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* Locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; ++i) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].head = K_TID_NONE;
            g_locks[i].tail = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    kernel_thread *t;
    kernel_lock *l;

    if (g_current == K_TID_NONE)
        return -K_EINVAL;
    if (!valid_lock(lock))
        return -K_EINVAL;

    t = &g_threads[g_current];
    l = &g_locks[lock];

    /* Retry of an already pending acquire. */
    if (t->wait_type == WT_LOCK && t->wait_obj == lock) {
        if (l->owner == g_current) {
            t->wait_type = WT_NONE;
            t->wait_obj = K_TID_NONE;
            return 0;
        }
        if (queue_contains(l->head, g_current)) {
            t->state = K_BLOCKED;
            return K_PENDING;
        }
        /* The pending acquire was already satisfied (ownership was handed
         * over and later released); it is no longer a pending call. */
        t->wait_type = WT_NONE;
        t->wait_obj = K_TID_NONE;
    }

    if (l->owner == g_current)
        return 0;

    /* Never enqueue the same thread twice. */
    if (queue_contains(l->head, g_current)) {
        t->state = K_BLOCKED;
        return K_PENDING;
    }

    if (l->owner == K_TID_NONE) {
        l->owner = g_current;
        return 0;
    }

    queue_push_tail(&l->head, &l->tail, g_current);
    t->wait_type = WT_LOCK;
    t->wait_obj = lock;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    kernel_lock *l;

    if (!valid_lock(lock))
        return -K_EINVAL;

    l = &g_locks[lock];

    if (g_current == K_TID_NONE || l->owner != g_current)
        return -K_EPERM;

    l->owner = K_TID_NONE;
    handoff_lock(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    kernel_lock *l;

    if (!valid_lock(lock))
        return -K_EINVAL;

    l = &g_locks[lock];
    if (l->owner != K_TID_NONE || l->head != K_TID_NONE)
        return -K_EBUSY;

    l->used = 0;
    l->owner = K_TID_NONE;
    l->head = K_TID_NONE;
    l->tail = K_TID_NONE;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!valid_lock(lock))
        return K_TID_NONE;
    return g_locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* Condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; ++i) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].head = K_TID_NONE;
            g_conds[i].tail = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    kernel_thread *t;
    kernel_cond *c;
    kernel_lock *l;

    if (g_current == K_TID_NONE)
        return -K_EINVAL;

    t = &g_threads[g_current];

    /* Retry after a signal/broadcast.  This must be recognised before the
     * handle checks: a signalled waiter has already been removed from the
     * condition queue, so the condition may have been destroyed (and its
     * handle reused) by the time the waiter runs again. */
    if (t->wait_type == WT_COND && t->wait_obj == cond) {
        if (t->wait_lock != lock || !valid_lock(lock))
            return -K_EINVAL;
        l = &g_locks[lock];
        if (l->owner == g_current) {
            t->wait_type = WT_NONE;
            t->wait_obj = K_TID_NONE;
            t->wait_lock = K_TID_NONE;
            return 0;
        }
        if (queue_contains(l->head, g_current)) {
            t->state = K_BLOCKED;
            return K_PENDING;
        }
        /* The pending wait was already satisfied; treat a subsequent call
         * as a fresh wait. */
        t->wait_type = WT_NONE;
        t->wait_obj = K_TID_NONE;
        t->wait_lock = K_TID_NONE;
    }

    if (!valid_cond(cond) || !valid_lock(lock))
        return -K_EINVAL;

    c = &g_conds[cond];
    l = &g_locks[lock];

    /* First wait: the caller must own the lock. */
    if (l->owner != g_current)
        return -K_EINVAL;

    if (!queue_contains(c->head, g_current)) {
        queue_push_tail(&c->head, &c->tail, g_current);
        t->wait_type = WT_COND;
        t->wait_obj = cond;
        t->wait_lock = lock;
    }

    /* Atomically release the lock, handing it to a lock waiter if any. */
    l->owner = K_TID_NONE;
    handoff_lock(lock);

    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    kernel_cond *c;
    kernel_lock *l;
    int tid;
    int lock;

    if (!valid_cond(cond))
        return -K_EINVAL;

    c = &g_conds[cond];
    if (c->head == K_TID_NONE)
        return 0;               /* signals are not remembered */

    tid = queue_pop_head(&c->head, &c->tail);
    lock = g_threads[tid].wait_lock;

    if (!valid_lock(lock))
        return -K_EINVAL;

    l = &g_locks[lock];

    /* Move to the FRONT of the lock queue so it cannot be overtaken. */
    queue_push_front(&l->head, &l->tail, tid);

    /* The waiter can only proceed once it owns the lock.  If the lock is
     * free, hand it over right away; otherwise the waiter stays blocked in
     * the lock queue and is made READY by the handoff performed when the
     * current owner releases the lock. */
    if (l->owner == K_TID_NONE) {
        int head = queue_pop_head(&l->head, &l->tail);
        l->owner = head;
        make_ready(head);
    }

    return 0;
}

int k_cond_broadcast(int cond)
{
    kernel_cond *c;
    int ids[K_MAX_THREADS];
    int n = 0;
    int i;

    if (!valid_cond(cond))
        return -K_EINVAL;

    c = &g_conds[cond];
    while (c->head != K_TID_NONE && n < K_MAX_THREADS)
        ids[n++] = queue_pop_head(&c->head, &c->tail);

    /* Insert in reverse order so the queue keeps FIFO waiter order. */
    for (i = n - 1; i >= 0; --i) {
        int tid = ids[i];
        int lock = g_threads[tid].wait_lock;
        kernel_lock *l;

        if (!valid_lock(lock))
            continue;
        l = &g_locks[lock];
        queue_push_front(&l->head, &l->tail, tid);
    }

    /* A free lock is immediately acquired by its first broadcast waiter;
     * the rest stay blocked in the lock queue until ownership is handed to
     * them by their predecessor's release. */
    for (i = 0; i < n; ++i) {
        int tid = ids[i];
        int lock = g_threads[tid].wait_lock;
        kernel_lock *l;

        if (!valid_lock(lock))
            continue;
        l = &g_locks[lock];
        if (l->owner == K_TID_NONE && l->head != K_TID_NONE) {
            int head = queue_pop_head(&l->head, &l->tail);
            l->owner = head;
            make_ready(head);
        }
    }

    return 0;
}

int k_cond_destroy(int cond)
{
    kernel_cond *c;

    if (!valid_cond(cond))
        return -K_EINVAL;

    c = &g_conds[cond];
    if (c->head != K_TID_NONE)
        return -K_EBUSY;

    c->used = 0;
    c->head = K_TID_NONE;
    c->tail = K_TID_NONE;
    return 0;
}
