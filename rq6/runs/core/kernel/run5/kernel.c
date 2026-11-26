#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in the fixed tables below.  There is no dynamic
 * allocation, no preemption and no real concurrency: k_run() invokes one READY
 * thread function at a time.
 */

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    unsigned long seq;          /* READY ordering stamp (older == smaller) */
    int yielded;                /* k_yield() already re-queued this turn */
    int wait_cond;              /* cond handle of a pending k_cond_wait, or -1 */
    int wait_lock;              /* lock associated with that wait, or -1 */
    int waiting_join;           /* a k_join() is pending for this thread */
    int join_tid;
    unsigned long join_gen;     /* target incarnation when join blocked */
    unsigned long gen;          /* incarnation counter of this slot */
    int join_waiters[K_MAX_THREADS]; /* threads blocked in k_join(this tid) */
    int join_count;
} thread_slot;

typedef struct {
    int used;
    int owner;
    int q[K_MAX_THREADS];
    int qcount;
} lock_slot;

typedef struct {
    int used;
    int q[K_MAX_THREADS];
    int qcount;
} cond_slot;

static thread_slot g_threads[K_MAX_THREADS];
static lock_slot   g_locks[K_MAX_LOCKS];
static cond_slot   g_conds[K_MAX_CONDS];
static int          g_current;
static unsigned long g_seq;

/* ------------------------------------------------------------------ */
/* Small helpers                                                      */
/* ------------------------------------------------------------------ */

static unsigned long next_seq(void)
{
    g_seq++;
    return g_seq;
}

static int lock_valid(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && g_locks[h].used;
}

static int cond_valid(int h)
{
    return h >= 0 && h < K_MAX_CONDS && g_conds[h].used;
}

static void wake_blocked(int tid)
{
    if (tid >= 0 && tid < K_MAX_THREADS &&
        g_threads[tid].state == K_BLOCKED) {
        g_threads[tid].state = K_READY;
        g_threads[tid].seq = next_seq();
    }
}

/* ----- lock FIFO queue -------------------------------------------- */

static int lq_find(int l, int tid)
{
    int i;
    for (i = 0; i < g_locks[l].qcount; i++) {
        if (g_locks[l].q[i] == tid)
            return i;
    }
    return -1;
}

static void lq_remove_at(int l, int i)
{
    int j;
    for (j = i; j + 1 < g_locks[l].qcount; j++)
        g_locks[l].q[j] = g_locks[l].q[j + 1];
    g_locks[l].qcount--;
    g_locks[l].q[g_locks[l].qcount] = -1;
}

static void lq_push_back(int l, int tid)
{
    if (lq_find(l, tid) >= 0)
        return;
    if (g_locks[l].qcount >= K_MAX_THREADS)
        return;
    g_locks[l].q[g_locks[l].qcount] = tid;
    g_locks[l].qcount++;
}

static void lq_push_front(int l, int tid)
{
    int pos = lq_find(l, tid);
    int i;

    if (pos >= 0)
        lq_remove_at(l, pos);
    if (g_locks[l].qcount >= K_MAX_THREADS)
        return;
    for (i = g_locks[l].qcount; i > 0; i--)
        g_locks[l].q[i] = g_locks[l].q[i - 1];
    g_locks[l].q[0] = tid;
    g_locks[l].qcount++;
}

static int lq_pop_front(int l)
{
    int tid = g_locks[l].q[0];
    lq_remove_at(l, 0);
    return tid;
}

/* ----- condition FIFO queue --------------------------------------- */

static void cq_push_back(int c, int tid)
{
    if (g_conds[c].qcount >= K_MAX_THREADS)
        return;
    g_conds[c].q[g_conds[c].qcount] = tid;
    g_conds[c].qcount++;
}

static int cq_pop_front(int c)
{
    int tid = g_conds[c].q[0];
    int i;

    for (i = 0; i + 1 < g_conds[c].qcount; i++)
        g_conds[c].q[i] = g_conds[c].q[i + 1];
    g_conds[c].qcount--;
    g_conds[c].q[g_conds[c].qcount] = -1;
    return tid;
}

/* ----- join FIFO queue -------------------------------------------- */

static void jq_add(int tid, int joiner)
{
    thread_slot *t = &g_threads[tid];
    int i;

    for (i = 0; i < t->join_count; i++) {
        if (t->join_waiters[i] == joiner)
            return;
    }
    if (t->join_count >= K_MAX_THREADS)
        return;
    t->join_waiters[t->join_count] = joiner;
    t->join_count++;
}

static void jq_wake_all(int tid)
{
    thread_slot *t = &g_threads[tid];
    int i;

    for (i = 0; i < t->join_count; i++)
        wake_blocked(t->join_waiters[i]);
    for (i = 0; i < t->join_count; i++)
        t->join_waiters[i] = -1;
    t->join_count = 0;
}

/* ----- lock ownership handoff ------------------------------------- */

static void lock_handoff(int l)
{
    lock_slot *L = &g_locks[l];

    if (L->qcount > 0) {
        int w = lq_pop_front(l);
        L->owner = w;
        wake_blocked(w);
    } else {
        L->owner = K_TID_NONE;
    }
}

static int pick_ready(void)
{
    int best = -1;
    unsigned long best_seq = 0;
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state != K_READY)
            continue;
        if (best < 0 || g_threads[i].seq < best_seq ||
            (g_threads[i].seq == best_seq && i < best)) {
            best = i;
            best_seq = g_threads[i].seq;
        }
    }
    return best;
}

/* ------------------------------------------------------------------ */
/* Kernel lifecycle and thread operations                             */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    int i, j;

    for (i = 0; i < K_MAX_THREADS; i++) {
        thread_slot *t = &g_threads[i];
        t->fn = NULL;
        t->arg = NULL;
        t->state = K_UNUSED;
        t->seq = 0;
        t->yielded = 0;
        t->wait_cond = -1;
        t->wait_lock = -1;
        t->waiting_join = 0;
        t->join_tid = -1;
        t->join_gen = 0;
        t->gen = 0;
        t->join_count = 0;
        for (j = 0; j < K_MAX_THREADS; j++)
            t->join_waiters[j] = -1;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].qcount = 0;
        for (j = 0; j < K_MAX_THREADS; j++)
            g_locks[i].q[j] = -1;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].qcount = 0;
        for (j = 0; j < K_MAX_THREADS; j++)
            g_conds[i].q[j] = -1;
    }
    g_current = K_TID_NONE;
    g_seq = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == NULL)
        return K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; i++) {
        thread_slot *t = &g_threads[i];
        int j;

        if (t->state != K_UNUSED && t->state != K_EXITED)
            continue;

        t->fn = fn;
        t->arg = arg;
        t->state = K_READY;
        t->seq = next_seq();
        t->yielded = 0;
        t->wait_cond = -1;
        t->wait_lock = -1;
        t->waiting_join = 0;
        t->join_tid = -1;
        t->join_gen = 0;
        t->join_count = 0;
        t->gen++;
        for (j = 0; j < K_MAX_THREADS; j++)
            t->join_waiters[j] = -1;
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
    int saved;

    if (max_steps < 0)
        return -1;

    saved = g_current;
    while (steps < max_steps) {
        int tid = pick_ready();
        thread_slot *t;

        if (tid < 0)
            break;

        t = &g_threads[tid];
        g_current = tid;
        t->yielded = 0;
        t->fn(t->arg);

        if (t->state == K_READY && !t->yielded)
            t->seq = next_seq();

        g_current = K_TID_NONE;
        steps++;
    }
    g_current = saved;
    return steps;
}

void k_yield(void)
{
    thread_slot *t;

    if (g_current < 0)
        return;
    t = &g_threads[g_current];
    if (t->state != K_READY)
        return;
    t->seq = next_seq();
    t->yielded = 1;
}

void k_exit(void)
{
    thread_slot *t;

    if (g_current < 0)
        return;
    t = &g_threads[g_current];
    if (t->state == K_EXITED)
        return;
    t->state = K_EXITED;
    jq_wake_all(g_current);
}

int k_join(int tid)
{
    int cur = g_current;
    thread_slot *jt;

    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;
    if (tid == cur)
        return -K_EINVAL;

    jt = (cur >= 0) ? &g_threads[cur] : NULL;

    /* The join was already satisfied by an incarnation of the target that has
     * since exited and whose slot has been reused. */
    if (jt != NULL && jt->waiting_join && jt->join_tid == tid &&
        jt->join_gen != g_threads[tid].gen) {
        jt->waiting_join = 0;
        jt->join_tid = -1;
        return 0;
    }

    if (g_threads[tid].state == K_UNUSED)
        return -K_EINVAL;

    if (g_threads[tid].state == K_EXITED) {
        if (jt != NULL && jt->waiting_join && jt->join_tid == tid) {
            jt->waiting_join = 0;
            jt->join_tid = -1;
        }
        return 0;
    }

    /* It would block; blocking calls need a step context. */
    if (jt == NULL)
        return -K_EINVAL;

    jt->waiting_join = 1;
    jt->join_tid = tid;
    jt->join_gen = g_threads[tid].gen;
    jq_add(tid, cur);
    jt->state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* Locks                                                              */
/* ------------------------------------------------------------------ */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].qcount = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    lock_slot *L;

    if (g_current < 0 || !lock_valid(lock))
        return -K_EINVAL;

    L = &g_locks[lock];
    if (L->owner == g_current)
        return 0;
    if (L->owner == K_TID_NONE) {
        L->owner = g_current;
        return 0;
    }

    lq_push_back(lock, g_current);
    g_threads[g_current].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_current < 0 || g_locks[lock].owner != g_current)
        return -K_EPERM;

    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_locks[lock].owner != K_TID_NONE || g_locks[lock].qcount != 0)
        return -K_EBUSY;

    g_locks[lock].used = 0;
    g_locks[lock].qcount = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return g_locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* Condition variables                                                */
/* ------------------------------------------------------------------ */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].qcount = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int cur = g_current;
    thread_slot *t;

    if (cur < 0)
        return -K_EINVAL;

    t = &g_threads[cur];

    /* Resumption of a wait that was already signalled.  The marker is checked
     * before handle validity so a destroyed (or reused) condition object can
     * never lose a wakeup: once the lock is held again the wait completes. */
    if (cond >= 0 && cond < K_MAX_CONDS && t->wait_cond == cond) {
        int lk = t->wait_lock;

        if (lk >= 0 && lk < K_MAX_LOCKS && g_locks[lk].owner == cur) {
            t->wait_cond = -1;
            t->wait_lock = -1;
            return 0;
        }
        /* Not re-acquired yet; it is already queued on the lock (signal or
         * broadcast moved it there), so it must simply stay blocked. */
        if (lk >= 0 && lk < K_MAX_LOCKS && g_locks[lk].used &&
            g_locks[lk].owner != K_TID_NONE &&
            lq_find(lk, cur) < 0) {
            lq_push_front(lk, cur);
        }
        t->state = K_BLOCKED;
        return K_PENDING;
    }

    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;
    if (g_locks[lock].owner != cur)
        return -K_EINVAL;

    t->wait_cond = cond;
    t->wait_lock = lock;
    cq_push_back(cond, cur);
    lock_handoff(lock);
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int w, lk;
    lock_slot *L;

    if (!cond_valid(cond))
        return -K_EINVAL;
    if (g_conds[cond].qcount == 0)
        return 0;

    w = cq_pop_front(cond);
    lk = g_threads[w].wait_lock;

    if (lk >= 0 && lk < K_MAX_LOCKS && g_locks[lk].used) {
        L = &g_locks[lk];
        if (L->owner == K_TID_NONE) {
            /* The lock is free: the waiter takes ownership right away and
             * can resume as soon as it is scheduled. */
            L->owner = w;
            wake_blocked(w);
        } else {
            /* The lock is still held elsewhere.  Park the waiter at the
             * front of the lock's queue but leave it blocked: it must stay
             * waiting for the lock to be released, and the release will
             * hand it the lock and make it ready. */
            lq_push_front(lk, w);
        }
    } else {
        wake_blocked(w);
    }
    return 0;
}

int k_cond_broadcast(int cond)
{
    int arr[K_MAX_THREADS];
    int queued[K_MAX_THREADS];
    int n, qn, i;

    if (!cond_valid(cond))
        return -K_EINVAL;

    n = g_conds[cond].qcount;
    if (n == 0)
        return 0;

    /* Drain the condition queue in FIFO order. */
    for (i = 0; i < n; i++)
        arr[i] = g_conds[cond].q[i];
    for (i = 0; i < K_MAX_THREADS; i++)
        g_conds[cond].q[i] = -1;
    g_conds[cond].qcount = 0;

    /* First pass, in FIFO order: hand the lock to waiters whose lock is free
     * (they can resume at once); everyone else is queued and stays blocked
     * until the lock is released to them. */
    qn = 0;
    for (i = 0; i < n; i++) {
        int w = arr[i];
        int lk = g_threads[w].wait_lock;

        if (lk >= 0 && lk < K_MAX_LOCKS && g_locks[lk].used &&
            g_locks[lk].owner == K_TID_NONE) {
            g_locks[lk].owner = w;
            wake_blocked(w);
        } else {
            queued[qn] = w;
            qn++;
        }
    }

    /* Second pass, in reverse FIFO order: push to the front of each lock queue
     * so that the waiters keep their relative order there. */
    for (i = qn - 1; i >= 0; i--) {
        int w = queued[i];
        int lk = g_threads[w].wait_lock;

        if (lk >= 0 && lk < K_MAX_LOCKS && g_locks[lk].used)
            lq_push_front(lk, w);
        else
            wake_blocked(w);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (g_conds[cond].qcount != 0)
        return -K_EBUSY;

    g_conds[cond].used = 0;
    g_conds[cond].qcount = 0;
    return 0;
}
