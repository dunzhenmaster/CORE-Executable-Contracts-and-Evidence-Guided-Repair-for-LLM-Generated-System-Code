#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in the fixed tables below; no allocator, no threads,
 * no signals and no atomics are used.
 *
 * Threads that block on a lock, on a condition variable or on a join keep a
 * "pending" record.  Because a blocked thread function is re-invoked from its
 * start, the record tells the kernel which operation is being retried.
 */

#define PEND_NONE 0
#define PEND_LOCK 1
#define PEND_COND 2
#define PEND_JOIN 3

typedef struct {
    int state;               /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;
    unsigned long seq;       /* age in the READY queue                    */
    int pend_kind;           /* PEND_NONE / PEND_LOCK / PEND_COND / PEND_JOIN */
    int pend_obj;            /* lock handle, cond handle or joined tid    */
    int pend_lock;           /* lock a condition wait is attached to     */
    unsigned long pend_gen;  /* generation of the condition waited on     */
    int cond_handover;       /* the pending condition wait was satisfied  */
} thread_t;

typedef struct {
    int used;
    int owner;               /* K_TID_NONE when free */
    int q[K_MAX_THREADS];    /* waiters, FIFO order */
    int qn;
} lock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];    /* waiters, FIFO order */
    int qn;
    unsigned long gen;
} cond_t;

static thread_t g_thread[K_MAX_THREADS];
static lock_t g_lock[K_MAX_LOCKS];
static cond_t g_cond[K_MAX_CONDS];
static int g_cur = K_TID_NONE;
static unsigned long g_tick;

/* ------------------------------------------------------------------ queues */

static void q_push(int *q, int *qn, int tid)
{
    if (*qn >= K_MAX_THREADS)
        return;
    q[*qn] = tid;
    (*qn)++;
}

static void q_push_front(int *q, int *qn, int tid)
{
    int i;

    if (*qn >= K_MAX_THREADS)
        return;
    for (i = *qn; i > 0; i--)
        q[i] = q[i - 1];
    q[0] = tid;
    (*qn)++;
}

static int q_pop_front(int *q, int *qn)
{
    int i, tid;

    if (*qn <= 0)
        return K_TID_NONE;
    tid = q[0];
    for (i = 1; i < *qn; i++)
        q[i - 1] = q[i];
    (*qn)--;
    return tid;
}

static void q_remove(int *q, int *qn, int tid)
{
    int i;

    for (i = 0; i < *qn; i++) {
        if (q[i] == tid) {
            for (; i + 1 < *qn; i++)
                q[i] = q[i + 1];
            (*qn)--;
            return;
        }
    }
}

/* --------------------------------------------------------------- utilities */

static int lock_valid(int l)
{
    return l >= 0 && l < K_MAX_LOCKS && g_lock[l].used;
}

static int cond_valid(int c)
{
    return c >= 0 && c < K_MAX_CONDS && g_cond[c].used;
}

static void thread_make_ready(int tid)
{
    g_thread[tid].state = K_READY;
    g_thread[tid].seq = ++g_tick;
}

/* Drop the pending record of a thread, removing it from every queue. */
static void drop_pending(int tid)
{
    thread_t *t = &g_thread[tid];

    if (t->pend_kind == PEND_LOCK) {
        if (lock_valid(t->pend_obj))
            q_remove(g_lock[t->pend_obj].q, &g_lock[t->pend_obj].qn, tid);
    } else if (t->pend_kind == PEND_COND) {
        if (cond_valid(t->pend_obj))
            q_remove(g_cond[t->pend_obj].q, &g_cond[t->pend_obj].qn, tid);
        if (lock_valid(t->pend_lock))
            q_remove(g_lock[t->pend_lock].q, &g_lock[t->pend_lock].qn, tid);
    }
    t->pend_kind = PEND_NONE;
    t->cond_handover = 0;
}

/* Release a lock and hand ownership to the longest waiting thread, if any. */
static void lock_release(int l)
{
    int w;

    g_lock[l].owner = K_TID_NONE;
    if (g_lock[l].qn <= 0)
        return;

    w = q_pop_front(g_lock[l].q, &g_lock[l].qn);
    g_lock[l].owner = w;
    if (g_thread[w].pend_kind == PEND_COND)
        g_thread[w].cond_handover = 1;
    if (g_thread[w].state == K_BLOCKED)
        thread_make_ready(w);
}

/* --------------------------------------------------------------- lifecycle */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_thread[i].state = K_UNUSED;
        g_thread[i].fn = NULL;
        g_thread[i].arg = NULL;
        g_thread[i].seq = 0;
        g_thread[i].pend_kind = PEND_NONE;
        g_thread[i].pend_obj = 0;
        g_thread[i].pend_lock = 0;
        g_thread[i].pend_gen = 0;
        g_thread[i].cond_handover = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_lock[i].used = 0;
        g_lock[i].owner = K_TID_NONE;
        g_lock[i].qn = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_cond[i].used = 0;
        g_cond[i].qn = 0;
        g_cond[i].gen = 0;
    }
    g_cur = K_TID_NONE;
    g_tick = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int slot = K_TID_NONE;
    int i;

    if (fn == NULL)
        return K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_thread[i].state == K_UNUSED) {
            slot = i;
            break;
        }
    }
    if (slot == K_TID_NONE) {
        for (i = 0; i < K_MAX_THREADS; i++) {
            if (g_thread[i].state == K_EXITED) {
                slot = i;
                break;
            }
        }
    }
    if (slot == K_TID_NONE)
        return K_TID_NONE;

    g_thread[slot].fn = fn;
    g_thread[slot].arg = arg;
    g_thread[slot].pend_kind = PEND_NONE;
    g_thread[slot].pend_obj = 0;
    g_thread[slot].pend_lock = 0;
    g_thread[slot].pend_gen = 0;
    g_thread[slot].cond_handover = 0;
    thread_make_ready(slot);
    return slot;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return g_thread[tid].state;
}

int k_current(void)
{
    return g_cur;
}

static int pick_next(void)
{
    int best = K_TID_NONE;
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_thread[i].state != K_READY)
            continue;
        if (best == K_TID_NONE) {
            best = i;
            continue;
        }
        if (g_thread[i].seq < g_thread[best].seq ||
            (g_thread[i].seq == g_thread[best].seq && i < best))
            best = i;
    }
    return best;
}

int k_run(int max_steps)
{
    int steps = 0;
    int tid;

    if (max_steps < 0)
        return -1;

    while (steps < max_steps) {
        tid = pick_next();
        if (tid == K_TID_NONE)
            break;

        g_cur = tid;
        g_thread[tid].fn(g_thread[tid].arg);
        g_cur = K_TID_NONE;
        steps++;

        if (g_thread[tid].state == K_READY)
            g_thread[tid].seq = ++g_tick;   /* back of the READY queue */
    }
    return steps;
}

void k_yield(void)
{
    if (g_cur == K_TID_NONE)
        return;
    if (g_thread[g_cur].state != K_READY)
        return;
    g_thread[g_cur].seq = ++g_tick;
}

void k_exit(void)
{
    int c = g_cur;
    int i;

    if (c == K_TID_NONE)
        return;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (g_lock[i].used && g_lock[i].owner == c)
            lock_release(i);
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (g_lock[i].used)
            q_remove(g_lock[i].q, &g_lock[i].qn, c);
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (g_cond[i].used)
            q_remove(g_cond[i].q, &g_cond[i].qn, c);
    }
    g_thread[c].pend_kind = PEND_NONE;
    g_thread[c].cond_handover = 0;
    g_thread[c].state = K_EXITED;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (i == c)
            continue;
        if (g_thread[i].state == K_BLOCKED &&
            g_thread[i].pend_kind == PEND_JOIN &&
            g_thread[i].pend_obj == c) {
            g_thread[i].pend_kind = PEND_NONE;
            thread_make_ready(i);
        }
    }
}

int k_join(int tid)
{
    int c = g_cur;

    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;
    if (tid == c)
        return -K_EINVAL;
    if (g_thread[tid].state == K_UNUSED)
        return -K_EINVAL;

    if (g_thread[tid].state == K_EXITED) {
        if (c != K_TID_NONE)
            g_thread[c].pend_kind = PEND_NONE;
        return 0;
    }
    if (c == K_TID_NONE)
        return -K_EINVAL;   /* nobody can be blocked outside a step */

    g_thread[c].pend_kind = PEND_JOIN;
    g_thread[c].pend_obj = tid;
    g_thread[c].state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------- locks */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_lock[i].used) {
            g_lock[i].used = 1;
            g_lock[i].owner = K_TID_NONE;
            g_lock[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int c = g_cur;
    thread_t *t;

    if (!lock_valid(lock))
        return -K_EINVAL;
    if (c == K_TID_NONE)
        return -K_EINVAL;

    t = &g_thread[c];

    /* Retry of a blocked acquire on this very lock. */
    if (t->pend_kind == PEND_LOCK && t->pend_obj == lock) {
        if (g_lock[lock].owner == c) {
            q_remove(g_lock[lock].q, &g_lock[lock].qn, c);
            t->pend_kind = PEND_NONE;
            return 0;
        }
        t->state = K_BLOCKED;
        return K_PENDING;
    }

    /*
     * Retry of a blocked condition wait: the thread is queued for this lock
     * and only returns from k_cond_wait() once it owns the lock again.
     */
    if (t->pend_kind == PEND_COND && t->pend_lock == lock) {
        if (g_lock[lock].owner == c)
            return 0;                 /* handover done, cond wait completes */
        t->state = K_BLOCKED;
        return K_PENDING;
    }

    if (t->pend_kind != PEND_NONE)
        drop_pending(c);

    if (g_lock[lock].owner == c)
        return -K_EPERM;              /* recursive acquire would deadlock */

    if (g_lock[lock].owner == K_TID_NONE) {
        g_lock[lock].owner = c;
        return 0;
    }

    q_push(g_lock[lock].q, &g_lock[lock].qn, c);
    t->pend_kind = PEND_LOCK;
    t->pend_obj = lock;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int c = g_cur;

    if (!lock_valid(lock))
        return -K_EINVAL;
    if (c == K_TID_NONE)
        return -K_EPERM;
    if (g_lock[lock].owner != c)
        return -K_EPERM;

    lock_release(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_lock[lock].owner != K_TID_NONE || g_lock[lock].qn > 0)
        return -K_EBUSY;

    g_lock[lock].used = 0;
    g_lock[lock].owner = K_TID_NONE;
    g_lock[lock].qn = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return g_lock[lock].owner;
}

/* ------------------------------------------------------- condition variables */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_cond[i].used) {
            g_cond[i].used = 1;
            g_cond[i].qn = 0;
            g_cond[i].gen++;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

/* Move a woken condition waiter to the front of its lock queue. */
static void cond_wake(int w, int grant_if_free)
{
    thread_t *t = &g_thread[w];
    int l = t->pend_lock;

    if (lock_valid(l)) {
        if (grant_if_free && g_lock[l].owner == K_TID_NONE) {
            g_lock[l].owner = w;
            t->cond_handover = 1;
        } else {
            q_push_front(g_lock[l].q, &g_lock[l].qn, w);
        }
    }
    if (t->state != K_READY)
        thread_make_ready(w);
    else
        t->seq = ++g_tick;
}

int k_cond_wait(int cond, int lock)
{
    int c = g_cur;
    thread_t *t;

    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;
    if (c == K_TID_NONE)
        return -K_EINVAL;

    t = &g_thread[c];

    /* Retry of a blocked condition wait on this condition and lock. */
    if (t->pend_kind == PEND_COND && t->pend_obj == cond &&
        t->pend_lock == lock && t->pend_gen == g_cond[cond].gen) {
        if (t->cond_handover && g_lock[lock].owner == c) {
            t->pend_kind = PEND_NONE;
            t->cond_handover = 0;
            return 0;
        }
        t->state = K_BLOCKED;
        return K_PENDING;
    }

    if (t->pend_kind != PEND_NONE)
        drop_pending(c);

    if (g_lock[lock].owner != c)
        return -K_EINVAL;

    q_push(g_cond[cond].q, &g_cond[cond].qn, c);
    t->pend_kind = PEND_COND;
    t->pend_obj = cond;
    t->pend_lock = lock;
    t->pend_gen = g_cond[cond].gen;
    t->cond_handover = 0;

    lock_release(lock);
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int w;

    if (!cond_valid(cond))
        return -K_EINVAL;
    if (g_cond[cond].qn <= 0)
        return 0;

    w = q_pop_front(g_cond[cond].q, &g_cond[cond].qn);
    cond_wake(w, 1);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int waiters[K_MAX_THREADS];
    int n, i, l;

    if (!cond_valid(cond))
        return -K_EINVAL;

    n = g_cond[cond].qn;
    for (i = 0; i < n; i++)
        waiters[i] = g_cond[cond].q[i];
    g_cond[cond].qn = 0;

    /* Insert in reverse so that the queue keeps the original FIFO order. */
    for (i = n - 1; i >= 0; i--)
        cond_wake(waiters[i], 0);

    /* Hand a free lock to the longest waiting woken thread. */
    for (i = 0; i < n; i++) {
        l = g_thread[waiters[i]].pend_lock;
        if (!lock_valid(l))
            continue;
        if (g_lock[l].owner == K_TID_NONE && g_lock[l].qn > 0) {
            int w = q_pop_front(g_lock[l].q, &g_lock[l].qn);
            g_lock[l].owner = w;
            if (g_thread[w].pend_kind == PEND_COND)
                g_thread[w].cond_handover = 1;
        }
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    int i;

    if (!cond_valid(cond))
        return -K_EINVAL;
    if (g_cond[cond].qn > 0)
        return -K_EBUSY;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_thread[i].pend_kind == PEND_COND && g_thread[i].pend_obj == cond)
            return -K_EBUSY;
    }

    g_cond[cond].used = 0;
    g_cond[cond].qn = 0;
    g_cond[cond].gen++;
    return 0;
}
