#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in the fixed-size static tables below: no allocator,
 * no threads, no signals, no atomics. The caller drives progress one step at a
 * time through k_run(); within a step exactly one READY thread's function runs.
 */

typedef struct {
    int         state;      /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void       *arg;
    int         ready_seq;  /* FIFO age tag, refreshed on every READY entry  */
    int         wait_cond;  /* cond handle currently waited on, or -1       */
} k_thread_t;

typedef struct {
    int used;
    int owner;                          /* tid or K_TID_NONE */
    int waiters[K_MAX_THREADS];         /* FIFO acquirer queue */
    int nwait;
} k_lock_t;

typedef struct {
    int tid;
    int lock;                           /* lock held when k_cond_wait began */
} k_cond_entry_t;

typedef struct {
    int used;
    k_cond_entry_t waiters[K_MAX_THREADS]; /* FIFO cond queue */
    int nwait;
} k_cond_t;

static k_thread_t k_threads[K_MAX_THREADS];
static k_lock_t   k_locks[K_MAX_LOCKS];
static k_cond_t   k_conds[K_MAX_CONDS];

/* Join wait queues, one per target tid, in join (FIFO) order. */
static int k_joinq[K_MAX_THREADS][K_MAX_THREADS];
static int k_joinn[K_MAX_THREADS];

static int cur_tid;     /* tid inside a step, K_TID_NONE otherwise */
static int k_seq;       /* monotonic READY-enqueue counter */

/* ------------------------------------------------------------------ */
/* Small internal helpers                                              */
/* ------------------------------------------------------------------ */

static int k_in_step(void)
{
    return cur_tid != K_TID_NONE;
}

static int k_valid_lock(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && k_locks[h].used;
}

static int k_valid_cond(int h)
{
    return h >= 0 && h < K_MAX_CONDS && k_conds[h].used;
}

static void k_make_ready(int tid)
{
    k_threads[tid].state = K_READY;
    k_threads[tid].ready_seq = ++k_seq;
}

static void k_lock_push_front(int lock, int tid)
{
    int i;
    for (i = k_locks[lock].nwait; i > 0; i--)
        k_locks[lock].waiters[i] = k_locks[lock].waiters[i - 1];
    k_locks[lock].waiters[0] = tid;
    k_locks[lock].nwait++;
}

static int k_lock_pop_front(int lock)
{
    int tid = k_locks[lock].waiters[0];
    int i;
    for (i = 1; i < k_locks[lock].nwait; i++)
        k_locks[lock].waiters[i - 1] = k_locks[lock].waiters[i];
    k_locks[lock].nwait--;
    return tid;
}

/* Release a lock known to be owned by the running thread (contract 5.3). */
static void k_release_owned(int lock)
{
    if (k_locks[lock].nwait > 0) {
        int next = k_lock_pop_front(lock);
        k_locks[lock].owner = next;
        k_make_ready(next);
    } else {
        k_locks[lock].owner = K_TID_NONE;
    }
}

/* ------------------------------------------------------------------ */
/* Lifecycle and scheduling                                            */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        k_threads[i].state     = K_UNUSED;
        k_threads[i].fn        = (k_thread_fn)0;
        k_threads[i].arg       = (void *)0;
        k_threads[i].ready_seq = 0;
        k_threads[i].wait_cond = -1;
        k_joinn[i]             = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        k_locks[i].used  = 0;
        k_locks[i].owner = K_TID_NONE;
        k_locks[i].nwait = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        k_conds[i].used  = 0;
        k_conds[i].nwait = 0;
    }
    cur_tid = K_TID_NONE;
    k_seq   = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == (k_thread_fn)0)
        return K_TID_NONE;

    /* Lowest reusable slot: UNUSED, or EXITED whose slot may be recycled. */
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (k_threads[i].state == K_UNUSED ||
            k_threads[i].state == K_EXITED) {
            k_threads[i].fn        = fn;
            k_threads[i].arg       = arg;
            k_threads[i].wait_cond = -1;
            k_make_ready(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return k_threads[tid].state;
}

int k_current(void)
{
    return cur_tid;
}

int k_run(int max_steps)
{
    int steps = 0;

    if (max_steps < 0)
        return -1;

    while (steps < max_steps) {
        int pick = K_TID_NONE;
        int i;

        /* Longest-READY first (smallest enqueue seq); tid breaks ties. */
        for (i = 0; i < K_MAX_THREADS; i++) {
            if (k_threads[i].state != K_READY)
                continue;
            if (pick == K_TID_NONE ||
                k_threads[i].ready_seq < k_threads[pick].ready_seq ||
                (k_threads[i].ready_seq == k_threads[pick].ready_seq &&
                 i < pick)) {
                pick = i;
            }
        }
        if (pick == K_TID_NONE)
            break;

        cur_tid = pick;
        k_threads[pick].fn(k_threads[pick].arg);
        cur_tid = K_TID_NONE;

        /* Still READY (plain return or k_yield): go to the back. */
        if (k_threads[pick].state == K_READY)
            k_make_ready(pick);

        steps++;
    }
    return steps;
}

void k_yield(void)
{
    /* Re-enqueue at the back is handled by k_run when the function returns. */
    if (!k_in_step())
        return;
}

void k_exit(void)
{
    int t;
    int i;

    if (!k_in_step())
        return;

    t = cur_tid;
    k_threads[t].state = K_EXITED;

    /* Wake every k_join waiter, in the order they joined (contract 3). */
    for (i = 0; i < k_joinn[t]; i++)
        k_make_ready(k_joinq[t][i]);
    k_joinn[t] = 0;
}

int k_join(int tid)
{
    int t;
    int i;

    /* Outside a step every join is -K_EINVAL, even on an exited target. */
    if (!k_in_step())
        return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS || tid == cur_tid)
        return -K_EINVAL;
    if (k_threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (k_threads[tid].state == K_EXITED)
        return 0;

    t = cur_tid;
    for (i = 0; i < k_joinn[tid]; i++) {
        if (k_joinq[tid][i] == t) {   /* already queued: do not duplicate */
            k_threads[t].state = K_BLOCKED;
            return K_PENDING;
        }
    }
    k_joinq[tid][k_joinn[tid]++] = t;
    k_threads[t].state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* Locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!k_locks[i].used) {
            k_locks[i].used  = 1;
            k_locks[i].owner = K_TID_NONE;
            k_locks[i].nwait = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int t;
    int i;

    if (!k_in_step() || !k_valid_lock(lock))
        return -K_EINVAL;

    t = cur_tid;

    if (k_locks[lock].owner == K_TID_NONE) {
        k_locks[lock].owner = t;
        return 0;
    }
    if (k_locks[lock].owner == t)
        return 0;   /* already owned: at most one holder invariant holds */

    /* Held by another: FIFO queue, never enqueue twice (contract 5.2/5.4). */
    for (i = 0; i < k_locks[lock].nwait; i++) {
        if (k_locks[lock].waiters[i] == t) {
            k_threads[t].state = K_BLOCKED;
            return K_PENDING;
        }
    }
    k_locks[lock].waiters[k_locks[lock].nwait++] = t;
    k_threads[t].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!k_in_step() || !k_valid_lock(lock))
        return -K_EINVAL;
    if (k_locks[lock].owner != cur_tid)
        return -K_EPERM;

    k_release_owned(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!k_valid_lock(lock))
        return -K_EINVAL;
    if (k_locks[lock].owner != K_TID_NONE || k_locks[lock].nwait > 0)
        return -K_EBUSY;

    k_locks[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!k_valid_lock(lock))
        return K_TID_NONE;
    return k_locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* Condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!k_conds[i].used) {
            k_conds[i].used  = 1;
            k_conds[i].nwait = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int t;

    if (!k_in_step() || !k_valid_cond(cond) || !k_valid_lock(lock))
        return -K_EINVAL;

    t = cur_tid;
    if (k_locks[lock].owner != t)
        return -K_EINVAL;   /* must hold the lock; state unchanged */

    /* Retry after a signal/broadcast: the lock has been re-acquired. */
    if (k_threads[t].wait_cond == cond) {
        k_threads[t].wait_cond = -1;
        return 0;
    }

    /* First wait: join the condition's FIFO queue (contract 6.9). */
    k_conds[cond].waiters[k_conds[cond].nwait].tid  = t;
    k_conds[cond].waiters[k_conds[cond].nwait].lock = lock;
    k_conds[cond].nwait++;
    k_threads[t].wait_cond = cond;

    /* Release the lock following the normal handoff rule, then block. */
    k_release_owned(lock);
    k_threads[t].state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    k_cond_entry_t e;
    int l;
    int i;

    if (!k_valid_cond(cond))
        return -K_EINVAL;
    if (k_conds[cond].nwait == 0)
        return 0;   /* no waiters: nothing remembered */

    e = k_conds[cond].waiters[0];
    for (i = 1; i < k_conds[cond].nwait; i++)
        k_conds[cond].waiters[i - 1] = k_conds[cond].waiters[i];
    k_conds[cond].nwait--;

    l = e.lock;

    /* Move to the front of the lock's queue; stays BLOCKED meanwhile. */
    k_lock_push_front(l, e.tid);

    if (k_locks[l].owner == K_TID_NONE) {
        /* Lock free: take it immediately and become READY (contract 6.10). */
        (void)k_lock_pop_front(l);
        k_locks[l].owner = e.tid;
        k_make_ready(e.tid);
    }
    return 0;
}

int k_cond_broadcast(int cond)
{
    k_cond_entry_t tmp[K_MAX_THREADS];
    int touched[K_MAX_LOCKS];
    int n;
    int nt = 0;
    int i;
    int j;

    if (!k_valid_cond(cond))
        return -K_EINVAL;

    n = k_conds[cond].nwait;
    if (n == 0)
        return 0;

    for (i = 0; i < n; i++)
        tmp[i] = k_conds[cond].waiters[i];
    k_conds[cond].nwait = 0;

    /*
     * Insert at each lock's queue front in reverse FIFO so the waiters keep
     * their relative FIFO order at the front of every affected lock queue
     * (contract 6.11).
     */
    for (i = n - 1; i >= 0; i--) {
        int l = tmp[i].lock;
        int seen = 0;

        k_lock_push_front(l, tmp[i].tid);
        for (j = 0; j < nt; j++) {
            if (touched[j] == l) {
                seen = 1;
                break;
            }
        }
        if (!seen)
            touched[nt++] = l;
    }

    /* For a free lock only the queue head acquires; the rest stay blocked. */
    for (j = 0; j < nt; j++) {
        int l = touched[j];
        if (k_locks[l].owner == K_TID_NONE && k_locks[l].nwait > 0) {
            int t = k_lock_pop_front(l);
            k_locks[l].owner = t;
            k_make_ready(t);
        }
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!k_valid_cond(cond))
        return -K_EINVAL;
    if (k_conds[cond].nwait > 0)
        return -K_EBUSY;

    k_conds[cond].used = 0;
    return 0;
}
