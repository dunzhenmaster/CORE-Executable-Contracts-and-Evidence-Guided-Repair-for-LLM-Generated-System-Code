/*
 * kernel.c -- deterministic cooperative kernel (see kernel.h).
 *
 * No allocation, no threads, no signals: every bit of bookkeeping lives in the
 * fixed tables below.
 *
 * A step invokes one READY thread function once.  The running thread is removed
 * from the ready ring while it runs; at the end of the step it is appended again
 * if it is still READY (which covers both "the function returned" and "the
 * function called k_yield").  A blocking call parks the thread (K_BLOCKED) and
 * returns K_PENDING so the function can return; the parked thread is made READY
 * again when the thing it waits for happens, and its function is re-invoked and
 * re-issues the same call, which then completes.
 */

#include "kernel.h"

/* In-progress (parked) blocking operation of a thread. */
#define P_NONE 0
#define P_COND 1
#define P_JOIN 2

typedef struct {
    k_thread_fn fn;
    void       *arg;
    int         state;      /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    int         pending;    /* P_* : which blocking call is in progress   */
    int         p_cond;     /* cond of a parked k_cond_wait               */
    int         p_lock;     /* lock of a parked k_cond_wait               */
    int         p_join_tid; /* target of a parked k_join                  */
    unsigned    joiners;    /* tids (bitmask) parked in k_join on this th */
} kthread_t;

typedef struct {
    int used;
    int owner;
    int wait[K_MAX_THREADS]; /* FIFO of threads waiting for ownership */
    int wait_len;
} klock_t;

typedef struct {
    int used;
    int wait[K_MAX_THREADS]; /* FIFO of threads parked in k_cond_wait */
    int wait_len;
} kcond_t;

static kthread_t g_th[K_MAX_THREADS];
static klock_t   g_lk[K_MAX_LOCKS];
static kcond_t   g_cv[K_MAX_CONDS];

/* Ready ring: one entry per READY thread, oldest first. */
static int g_ready[K_MAX_THREADS];
static int g_ready_head;
static int g_ready_len;

static int g_cur; /* tid currently being invoked, or K_TID_NONE */

/* ------------------------------ ready queue ------------------------------ */

static int ready_contains(int tid)
{
    int i;
    for (i = 0; i < g_ready_len; i++)
        if (g_ready[(g_ready_head + i) % K_MAX_THREADS] == tid)
            return 1;
    return 0;
}

static void ready_push(int tid)
{
    if (g_ready_len >= K_MAX_THREADS)
        return;
    g_ready[(g_ready_head + g_ready_len) % K_MAX_THREADS] = tid;
    g_ready_len++;
}

static int ready_pop(void)
{
    int tid;
    if (g_ready_len == 0)
        return K_TID_NONE;
    tid = g_ready[g_ready_head];
    g_ready_head = (g_ready_head + 1) % K_MAX_THREADS;
    g_ready_len--;
    return tid;
}

/* Make a thread READY and place it at the back of the ready queue. */
static void ready_wake(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return;
    g_th[tid].state = K_READY;
    if (!ready_contains(tid))
        ready_push(tid);
}

/* ----------------------------- lock wait queue ---------------------------- */

static int lq_contains(const klock_t *l, int tid)
{
    int i;
    for (i = 0; i < l->wait_len; i++)
        if (l->wait[i] == tid)
            return 1;
    return 0;
}

static void lq_push_back(klock_t *l, int tid)
{
    if (l->wait_len < K_MAX_THREADS)
        l->wait[l->wait_len++] = tid;
}

static void lq_push_front(klock_t *l, int tid)
{
    int i;
    if (l->wait_len >= K_MAX_THREADS)
        return;
    for (i = l->wait_len; i > 0; i--)
        l->wait[i] = l->wait[i - 1];
    l->wait[0] = tid;
    l->wait_len++;
}

static int lq_remove(klock_t *l, int tid)
{
    int i, j;
    for (i = 0; i < l->wait_len; i++) {
        if (l->wait[i] == tid) {
            for (j = i + 1; j < l->wait_len; j++)
                l->wait[j - 1] = l->wait[j];
            l->wait_len--;
            return 1;
        }
    }
    return 0;
}

/* Release ownership: hand it directly to the longest-waiting queued thread. */
static void lock_handoff(klock_t *l)
{
    int w;
    if (l->wait_len > 0) {
        w = l->wait[0];
        lq_remove(l, w);
        l->owner = w;
        ready_wake(w);
    } else {
        l->owner = K_TID_NONE;
    }
}

/* ------------------------------ lifecycle -------------------------------- */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_th[i].fn = 0;
        g_th[i].arg = 0;
        g_th[i].state = K_UNUSED;
        g_th[i].pending = P_NONE;
        g_th[i].p_cond = K_HANDLE_NONE;
        g_th[i].p_lock = K_HANDLE_NONE;
        g_th[i].p_join_tid = K_TID_NONE;
        g_th[i].joiners = 0u;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_lk[i].used = 0;
        g_lk[i].owner = K_TID_NONE;
        g_lk[i].wait_len = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_cv[i].used = 0;
        g_cv[i].wait_len = 0;
    }
    g_ready_head = 0;
    g_ready_len = 0;
    g_cur = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == 0)
        return K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_th[i].state == K_UNUSED || g_th[i].state == K_EXITED) {
            g_th[i].fn = fn;
            g_th[i].arg = arg;
            g_th[i].state = K_READY;
            g_th[i].pending = P_NONE;
            g_th[i].p_cond = K_HANDLE_NONE;
            g_th[i].p_lock = K_HANDLE_NONE;
            g_th[i].p_join_tid = K_TID_NONE;
            g_th[i].joiners = 0u;
            if (!ready_contains(i))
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
    return g_th[tid].state;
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

    while (steps < max_steps) {
        int tid = ready_pop();
        if (tid == K_TID_NONE)
            break;

        g_cur = tid;
        g_th[tid].fn(g_th[tid].arg);
        g_cur = K_TID_NONE;
        steps++;

        /* Still runnable (function returned, or called k_yield): back of queue. */
        if (g_th[tid].state == K_READY && !ready_contains(tid))
            ready_push(tid);
    }
    return steps;
}

void k_yield(void)
{
    /* The running thread is re-queued at the end of the step in any case, so
     * yielding the rest of the turn needs no extra bookkeeping. */
}

void k_exit(void)
{
    unsigned m;
    int i;

    if (g_cur == K_TID_NONE)
        return;

    g_th[g_cur].state = K_EXITED;
    g_th[g_cur].pending = P_NONE;

    /* Drop the caller from any queue it might still sit in. */
    for (i = 0; i < K_MAX_LOCKS; i++)
        if (g_lk[i].used)
            lq_remove(&g_lk[i], g_cur);
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (g_cv[i].used) {
            int j;
            for (j = 0; j < g_cv[i].wait_len; j++) {
                if (g_cv[i].wait[j] == g_cur) {
                    int k;
                    for (k = j + 1; k < g_cv[i].wait_len; k++)
                        g_cv[i].wait[k - 1] = g_cv[i].wait[k];
                    g_cv[i].wait_len--;
                    break;
                }
            }
        }
    }

    /* Wake everyone blocked in k_join on this thread, oldest tid first. */
    m = g_th[g_cur].joiners;
    g_th[g_cur].joiners = 0u;
    for (i = 0; i < K_MAX_THREADS; i++)
        if (m & (1u << i))
            ready_wake(i);
}

int k_join(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;
    if (g_cur == K_TID_NONE)
        return -K_EINVAL;
    if (tid == g_cur)
        return -K_EINVAL;
    if (g_th[tid].state == K_UNUSED)
        return -K_EINVAL;

    /* Retry of a parked join: the target has exited (or its slot was recycled
     * after it exited), so the join is satisfied. */
    if (g_th[g_cur].pending == P_JOIN && g_th[g_cur].p_join_tid == tid)
        return 0;

    if (g_th[tid].state == K_EXITED)
        return 0;

    g_th[tid].joiners |= (1u << g_cur);
    g_th[g_cur].pending = P_JOIN;
    g_th[g_cur].p_join_tid = tid;
    g_th[g_cur].state = K_BLOCKED;
    return K_PENDING;
}

/* -------------------------------- locks ---------------------------------- */

int k_lock_create(void)
{
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_lk[i].used) {
            g_lk[i].used = 1;
            g_lk[i].owner = K_TID_NONE;
            g_lk[i].wait_len = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

static int lock_valid(int lock)
{
    return lock >= 0 && lock < K_MAX_LOCKS && g_lk[lock].used;
}

int k_lock_acquire(int lock)
{
    klock_t *l;

    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_cur == K_TID_NONE)
        return -K_EINVAL;

    l = &g_lk[lock];
    if (l->owner == g_cur)        /* free, or handed to us while parked */
        return 0;
    if (l->owner == K_TID_NONE) {
        l->owner = g_cur;
        return 0;
    }

    if (!lq_contains(l, g_cur))
        lq_push_back(l, g_cur);
    g_th[g_cur].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_cur == K_TID_NONE || g_lk[lock].owner != g_cur)
        return -K_EPERM;

    lock_handoff(&g_lk[lock]);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (g_lk[lock].owner != K_TID_NONE || g_lk[lock].wait_len > 0)
        return -K_EBUSY;

    g_lk[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return g_lk[lock].owner;
}

/* --------------------------- condition variables -------------------------- */

int k_cond_create(void)
{
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_cv[i].used) {
            g_cv[i].used = 1;
            g_cv[i].wait_len = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

static int cond_valid(int cond)
{
    return cond >= 0 && cond < K_MAX_CONDS && g_cv[cond].used;
}

static void cq_push_back(kcond_t *c, int tid)
{
    if (c->wait_len < K_MAX_THREADS)
        c->wait[c->wait_len++] = tid;
}

static int cq_remove_front(kcond_t *c)
{
    int tid, i;
    if (c->wait_len == 0)
        return K_TID_NONE;
    tid = c->wait[0];
    for (i = 1; i < c->wait_len; i++)
        c->wait[i - 1] = c->wait[i];
    c->wait_len--;
    return tid;
}

int k_cond_wait(int cond, int lock)
{
    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;
    if (g_cur == K_TID_NONE)
        return -K_EINVAL;

    /* Retry of a parked wait. */
    if (g_th[g_cur].pending == P_COND &&
        g_th[g_cur].p_cond == cond &&
        g_th[g_cur].p_lock == lock) {
        if (g_lk[lock].owner == g_cur) { /* lock was handed back to us */
            g_th[g_cur].pending = P_NONE;
            return 0;
        }
        /* Notified, but still queued for the lock: keep parking. */
        g_th[g_cur].state = K_BLOCKED;
        return K_PENDING;
    }

    if (g_lk[lock].owner != g_cur) /* k_cond_wait requires lock ownership */
        return -K_EINVAL;

    lock_handoff(&g_lk[lock]);
    cq_push_back(&g_cv[cond], g_cur);
    g_th[g_cur].pending = P_COND;
    g_th[g_cur].p_cond = cond;
    g_th[g_cur].p_lock = lock;
    g_th[g_cur].state = K_BLOCKED;
    return K_PENDING;
}

/* Move `w` (already popped from a cond queue) to the front of its lock queue. */
static void cond_waiter_to_lock(int w)
{
    int lk = g_th[w].p_lock;
    if (lk >= 0 && lk < K_MAX_LOCKS && g_lk[lk].used) {
        lq_remove(&g_lk[lk], w);
        lq_push_front(&g_lk[lk], w);
    }
    ready_wake(w);
}

int k_cond_signal(int cond)
{
    int w;

    if (!cond_valid(cond))
        return 0;
    if (g_cv[cond].wait_len == 0)
        return 0;

    w = cq_remove_front(&g_cv[cond]);
    cond_waiter_to_lock(w);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int n, i, batch[K_MAX_THREADS];

    if (!cond_valid(cond))
        return 0;
    n = g_cv[cond].wait_len;
    if (n == 0)
        return 0;

    for (i = 0; i < n; i++)
        batch[i] = g_cv[cond].wait[i];
    g_cv[cond].wait_len = 0;

    /* Prepend oldest last so the final order stays FIFO. */
    for (i = n - 1; i >= 0; i--)
        cond_waiter_to_lock(batch[i]);
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (g_cv[cond].wait_len > 0)
        return -K_EBUSY;

    g_cv[cond].used = 0;
    return 0;
}
