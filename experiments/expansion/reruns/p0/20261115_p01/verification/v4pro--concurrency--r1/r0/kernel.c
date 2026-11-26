#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in the fixed tables below (or in the kernel's own
 * statics): no system allocator, no threads, no signals, no atomics.
 */

typedef struct {
    k_thread_fn fn;
    void       *arg;
    int         state;      /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    int         in_ready_q; /* currently sitting in g_ready */
    int         op;         /* 0 none, 1 lock acquire, 2 cond wait, 3 join */
    int         op_lock;    /* lock handle used by op 1 / op 2 */
    int         op_cond;    /* cond handle used by op 2 */
    int         op_tid;     /* join target used by op 3 */
    int         joiners[K_MAX_THREADS];
    int         njoiners;
} kthread;

typedef struct {
    int used;
    int owner;              /* tid, or K_TID_NONE */
    int queue[K_MAX_THREADS];
    int qlen;
} klock;

typedef struct {
    int used;
    int queue[K_MAX_THREADS];
    int qlen;
} kcond;

static kthread g_threads[K_MAX_THREADS];
static klock   g_locks[K_MAX_LOCKS];
static kcond   g_conds[K_MAX_CONDS];

/* FIFO ring of READY tids; the head is the thread that has been READY the
 * longest. Threads made READY in the same instant are enqueued in ascending
 * tid order (ties in age are broken by the lower thread id). */
static int g_ready[K_MAX_THREADS];
static int g_ready_head;
static int g_ready_len;

static int g_cur = K_TID_NONE; /* tid being invoked, K_TID_NONE outside a step */

/* ------------------------------------------------------------------ */
/* Ready queue                                                         */
/* ------------------------------------------------------------------ */

static void ready_push(int tid)
{
    kthread *t = &g_threads[tid];

    if (t->in_ready_q)
        return;
    g_ready[(g_ready_head + g_ready_len) % K_MAX_THREADS] = tid;
    g_ready_len++;
    t->in_ready_q = 1;
}

static void ready_remove(int tid)
{
    kthread *t = &g_threads[tid];
    int i;

    if (!t->in_ready_q)
        return;
    for (i = 0; i < g_ready_len; i++) {
        int idx = (g_ready_head + i) % K_MAX_THREADS;
        if (g_ready[idx] == tid) {
            int j;
            for (j = i; j < g_ready_len - 1; j++)
                g_ready[(g_ready_head + j) % K_MAX_THREADS] =
                    g_ready[(g_ready_head + j + 1) % K_MAX_THREADS];
            g_ready_len--;
            break;
        }
    }
    t->in_ready_q = 0;
}

static int ready_pop(void)
{
    int tid = g_ready[g_ready_head];

    g_ready_head = (g_ready_head + 1) % K_MAX_THREADS;
    g_ready_len--;
    g_threads[tid].in_ready_q = 0;
    return tid;
}

/* Block the currently running thread. It leaves the ready queue (a yield may
 * have put it there earlier in the same step) and is not invoked again until
 * it is explicitly woken. */
static void block_current(void)
{
    g_threads[g_cur].state = K_BLOCKED;
    ready_remove(g_cur);
}

/* Make a thread READY again and put it at the back of the ready queue. */
static void wake_thread(int tid)
{
    g_threads[tid].state = K_READY;
    ready_push(tid);
}

/* ------------------------------------------------------------------ */
/* Lock wait queue                                                     */
/* ------------------------------------------------------------------ */

static void lockq_push_back(klock *l, int tid)
{
    l->queue[l->qlen++] = tid;
}

static void lockq_push_front(klock *l, int tid)
{
    int i;

    for (i = l->qlen; i > 0; i--)
        l->queue[i] = l->queue[i - 1];
    l->queue[0] = tid;
    l->qlen++;
}

static int lockq_pop_front(klock *l)
{
    int i;
    int tid = l->queue[0];

    for (i = 1; i < l->qlen; i++)
        l->queue[i - 1] = l->queue[i];
    l->qlen--;
    return tid;
}

/* Hand ownership directly to the longest-waiting queued thread, if any. */
static void lock_handoff(klock *l)
{
    if (l->qlen > 0) {
        int w = lockq_pop_front(l);
        l->owner = w;
        wake_thread(w);
    } else {
        l->owner = K_TID_NONE;
    }
}

/* ------------------------------------------------------------------ */
/* Threads                                                             */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].state = K_UNUSED;
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_threads[i].in_ready_q = 0;
        g_threads[i].op = 0;
        g_threads[i].njoiners = 0;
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
    g_ready_head = 0;
    g_ready_len = 0;
    g_cur = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int tid;

    if (fn == NULL)
        return K_TID_NONE;
    for (tid = 0; tid < K_MAX_THREADS; tid++)
        if (g_threads[tid].state == K_UNUSED ||
            g_threads[tid].state == K_EXITED)
            break;
    if (tid == K_MAX_THREADS)
        return K_TID_NONE;
    g_threads[tid].fn = fn;
    g_threads[tid].arg = arg;
    g_threads[tid].state = K_READY;
    g_threads[tid].in_ready_q = 0;
    g_threads[tid].op = 0;
    g_threads[tid].njoiners = 0;
    ready_push(tid);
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
    return g_cur;
}

int k_run(int max_steps)
{
    int steps = 0;

    if (max_steps < 0)
        return -1;
    if (g_cur != K_TID_NONE) /* no nested runs */
        return -1;
    while (steps < max_steps && g_ready_len > 0) {
        int tid = ready_pop();
        kthread *t = &g_threads[tid];

        g_cur = tid;
        t->fn(t->arg);
        g_cur = K_TID_NONE;

        /* A thread that simply returned (without yielding, blocking or
         * exiting) goes to the back of the READY queue. */
        if (t->state == K_READY && !t->in_ready_q)
            ready_push(tid);
        steps++;
    }
    return steps;
}

void k_yield(void)
{
    if (g_cur == K_TID_NONE)
        return;
    if (g_threads[g_cur].state != K_READY)
        return; /* already blocked or exited */
    ready_push(g_cur); /* back of the READY queue */
}

void k_exit(void)
{
    kthread *me;
    int js[K_MAX_THREADS];
    int jn, i, j;

    if (g_cur == K_TID_NONE)
        return;
    me = &g_threads[g_cur];
    if (me->state == K_EXITED)
        return;
    me->state = K_EXITED;
    ready_remove(g_cur);

    /* Wake every joiner; they all become READY at the same instant, so
     * enqueue them in ascending tid order (age ties -> lower tid). */
    jn = me->njoiners;
    for (i = 0; i < jn; i++)
        js[i] = me->joiners[i];
    me->njoiners = 0;
    for (i = 1; i < jn; i++) {
        int v = js[i];
        j = i - 1;
        while (j >= 0 && js[j] > v) {
            js[j + 1] = js[j];
            j--;
        }
        js[j + 1] = v;
    }
    for (i = 0; i < jn; i++)
        wake_thread(js[i]);
}

int k_join(int tid)
{
    kthread *me;
    kthread *target;

    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;
    if (g_cur == K_TID_NONE)
        return -K_EINVAL;
    if (tid == g_cur)
        return -K_EINVAL;
    me = &g_threads[g_cur];
    if (me->state != K_READY)
        return -K_EINVAL;
    target = &g_threads[tid];
    if (target->state == K_UNUSED)
        return -K_EINVAL;
    if (me->op == 3 && me->op_tid == tid) {
        /* We were woken because the target exited: the join is done. */
        me->op = 0;
        return 0;
    }
    if (target->state == K_EXITED)
        return 0;
    me->op = 3;
    me->op_tid = tid;
    block_current();
    target->joiners[target->njoiners++] = g_cur;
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
            g_locks[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    kthread *me;

    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return -K_EINVAL;
    if (g_cur == K_TID_NONE)
        return -K_EINVAL;
    me = &g_threads[g_cur];
    if (me->state != K_READY)
        return -K_EINVAL;

    /* A thread function is re-invoked from the top after being woken, so a
     * condition waiter replays the acquire that preceded its k_cond_wait().
     * The signal/broadcast path has already put that thread at the front of
     * this lock's queue (or handed it the lock), so this call must only report
     * whether the lock is ours yet: it must not disturb the lock queue and it
     * must not clobber the pending wait op. */
    if (me->op == 2 && me->op_lock == lock) {
        if (g_locks[lock].owner == g_cur)
            return 0;
        block_current();
        return K_PENDING;
    }
    if (g_locks[lock].owner == g_cur) {
        /* Ownership was handed to us while we were blocked: retry done. Clear
         * the op only if the pending operation is this acquire; a different
         * pending call (e.g. a condition wait reached by replaying the earlier
         * acquire) must survive the replay. */
        if (me->op == 1 && me->op_lock == lock)
            me->op = 0;
        return 0;
    }
    if (g_locks[lock].owner != K_TID_NONE) {
        me->op = 1;
        me->op_lock = lock;
        block_current();
        lockq_push_back(&g_locks[lock], g_cur);
        return K_PENDING;
    }
    g_locks[lock].owner = g_cur;
    me->op = 0;
    return 0;
}

int k_lock_release(int lock)
{
    kthread *me;

    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return -K_EINVAL;
    if (g_cur == K_TID_NONE)
        return -K_EPERM;
    me = &g_threads[g_cur];
    if (me->state != K_READY)
        return -K_EPERM;
    if (g_locks[lock].owner != g_cur)
        return -K_EPERM;
    lock_handoff(&g_locks[lock]);
    return 0;
}

int k_lock_destroy(int lock)
{
    int t;

    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return -K_EINVAL;
    if (g_locks[lock].owner != K_TID_NONE || g_locks[lock].qlen > 0)
        return -K_EBUSY;
    /* Also busy while a thread waits on a condition while holding the
     * intent to reacquire this lock. */
    for (t = 0; t < K_MAX_THREADS; t++)
        if ((g_threads[t].state == K_BLOCKED ||
             g_threads[t].state == K_READY) &&
            g_threads[t].op == 2 && g_threads[t].op_lock == lock)
            return -K_EBUSY;
    g_locks[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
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
            g_conds[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    kthread *me;

    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return -K_EINVAL;
    if (g_cur == K_TID_NONE)
        return -K_EINVAL;
    me = &g_threads[g_cur];
    if (me->state != K_READY)
        return -K_EINVAL;
    if (me->op == 2 && me->op_cond == cond && me->op_lock == lock) {
        /* Retry after being signalled: completes once we own the lock. */
        if (g_locks[lock].owner == g_cur) {
            me->op = 0;
            return 0;
        }
        /* Lock still held: block again, keeping our place in its queue. */
        block_current();
        return K_PENDING;
    }
    if (g_locks[lock].owner != g_cur)
        return -K_EPERM;
    /* Fresh wait: release the lock, then block on the condition. */
    lock_handoff(&g_locks[lock]);
    me->op = 2;
    me->op_cond = cond;
    me->op_lock = lock;
    block_current();
    g_conds[cond].queue[g_conds[cond].qlen++] = g_cur;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int w;
    int i;
    int l;

    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used)
        return 0;
    if (g_conds[cond].qlen == 0)
        return 0;
    w = g_conds[cond].queue[0]; /* longest-waiting waiter */
    for (i = 1; i < g_conds[cond].qlen; i++)
        g_conds[cond].queue[i - 1] = g_conds[cond].queue[i];
    g_conds[cond].qlen--;

    /* Move w to the front of its lock's queue; it receives the lock as
     * soon as it is released (hand it over right away if already free). */
    l = g_threads[w].op_lock;
    if (g_locks[l].owner == K_TID_NONE) {
        g_locks[l].owner = w;
    } else {
        lockq_push_front(&g_locks[l], w);
    }
    wake_thread(w);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int wlist[K_MAX_THREADS];
    int wn, i, t;

    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used)
        return 0;
    wn = g_conds[cond].qlen;
    for (i = 0; i < wn; i++)
        wlist[i] = g_conds[cond].queue[i];
    g_conds[cond].qlen = 0;

    /* Move the waiters to the front of their locks' queues, in FIFO order
     * per lock, so the longest-waiting waiter receives the lock first. */
    for (t = 0; t < K_MAX_LOCKS; t++) {
        int sub[K_MAX_THREADS];
        int sn = 0;
        int j;

        if (!g_locks[t].used)
            continue;
        for (i = 0; i < wn; i++)
            if (g_threads[wlist[i]].op_lock == t)
                sub[sn++] = wlist[i];
        if (sn == 0)
            continue;
        if (g_locks[t].owner == K_TID_NONE) {
            g_locks[t].owner = sub[0];
            for (j = sn - 1; j >= 1; j--)
                lockq_push_front(&g_locks[t], sub[j]);
        } else {
            for (j = sn - 1; j >= 0; j--)
                lockq_push_front(&g_locks[t], sub[j]);
        }
    }

    /* Wake every waiter; all became READY at the same instant, so enqueue
     * in ascending tid order (age ties -> lower tid). */
    for (t = 0; t < K_MAX_THREADS; t++)
        for (i = 0; i < wn; i++)
            if (wlist[i] == t)
                wake_thread(t);
    return 0;
}

int k_cond_destroy(int cond)
{
    int t;

    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used)
        return -K_EINVAL;
    if (g_conds[cond].qlen > 0)
        return -K_EBUSY;
    /* Busy too while a signalled waiter still has to reacquire its lock. */
    for (t = 0; t < K_MAX_THREADS; t++)
        if ((g_threads[t].state == K_BLOCKED ||
             g_threads[t].state == K_READY) &&
            g_threads[t].op == 2 && g_threads[t].op_cond == cond)
            return -K_EBUSY;
    g_conds[cond].used = 0;
    return 0;
}
