#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in the fixed tables below; no system allocator, no
 * threads, no signals. A blocking call (k_lock_acquire / k_cond_wait /
 * k_join) that cannot complete records a pending operation on the caller's
 * thread slot, marks the caller BLOCKED and returns K_PENDING; the thread
 * function returns immediately. When the kernel later re-invokes the thread
 * function, the call is retried: the API recognises the pending operation
 * and either completes it (returns 0) or blocks again.
 */

enum { R_NONE = 0, R_LOCK, R_JOIN, R_COND };

struct k_thread {
    int state;               /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED  */
    k_thread_fn fn;
    void *arg;
    unsigned long ready_seq; /* READY-time ordering; smaller runs first    */
    int retry;               /* pending blocking operation (R_*)           */
    int retry_lock;          /* lock of a pending acquire / cond wait      */
    int retry_cond;          /* condition of a pending cond wait           */
    int join_target;         /* tid of a pending join                      */
    unsigned long join_seq;  /* order in which joiners blocked             */
    int lq_prev, lq_next;    /* links in a lock wait queue                 */
    int cq_prev, cq_next;    /* links in a condition wait queue            */
};

struct k_lockobj {
    int used;
    int owner;               /* owning tid, or -1                          */
    int head, tail;          /* FIFO queue of threads waiting for the lock */
};

struct k_condobj {
    int used;
    int head, tail;          /* FIFO queue of threads waiting on the cond  */
};

static struct k_thread th[K_MAX_THREADS];
static struct k_lockobj locks[K_MAX_LOCKS];
static struct k_condobj conds[K_MAX_CONDS];

static int cur;                  /* tid being invoked, -1 outside a step */
static unsigned long seq_ctr;    /* monotonic counter for READY ordering */
static unsigned long join_ctr;   /* monotonic counter for join order     */

/* ------------------------------------------------------------------ */
/* Queue helpers (doubly linked, -1-terminated).                       */

static int lock_valid(int l)
{
    return l >= 0 && l < K_MAX_LOCKS && locks[l].used;
}

static int cond_valid(int c)
{
    return c >= 0 && c < K_MAX_CONDS && conds[c].used;
}

static void lq_push_tail(int l, int t)
{
    int tl = locks[l].tail;

    th[t].lq_prev = tl;
    th[t].lq_next = -1;
    if (tl == -1)
        locks[l].head = t;
    else
        th[tl].lq_next = t;
    locks[l].tail = t;
}

static void lq_push_head(int l, int t)
{
    int hd = locks[l].head;

    th[t].lq_next = hd;
    th[t].lq_prev = -1;
    if (hd == -1)
        locks[l].tail = t;
    else
        th[hd].lq_prev = t;
    locks[l].head = t;
}

static void lq_unlink(int l, int t)
{
    int p = th[t].lq_prev;
    int n = th[t].lq_next;

    if (p == -1)
        locks[l].head = n;
    else
        th[p].lq_next = n;
    if (n == -1)
        locks[l].tail = p;
    else
        th[n].lq_prev = p;
    th[t].lq_prev = -1;
    th[t].lq_next = -1;
}

static void cq_push_tail(int c, int t)
{
    int tl = conds[c].tail;

    th[t].cq_prev = tl;
    th[t].cq_next = -1;
    if (tl == -1)
        conds[c].head = t;
    else
        th[tl].cq_next = t;
    conds[c].tail = t;
}

static void cq_unlink(int c, int t)
{
    int p = th[t].cq_prev;
    int n = th[t].cq_next;

    if (p == -1)
        conds[c].head = n;
    else
        th[p].cq_next = n;
    if (n == -1)
        conds[c].tail = p;
    else
        th[n].cq_prev = p;
    th[t].cq_prev = -1;
    th[t].cq_next = -1;
}

/* Take ownership of a lock. Succeeds when the lock is completely free
 * (no owner, no handed-off waiter) or when the caller already owns it
 * (the retry after a hand-off). Returns 1 when the caller owns it.     */
static int lock_take_if_free(int l, int t)
{
    if (locks[l].owner == t)
        return 1;
    if (locks[l].owner == -1 && locks[l].head == -1) {
        locks[l].owner = t;
        return 1;
    }
    return 0;
}

/* Release a lock owned by the caller: hand ownership directly to the head
 * of the wait queue (it becomes READY; its retry completes with 0), or
 * leave the lock free when nobody waits.                                 */
static void lock_release_internal(int l)
{
    int h = locks[l].head;

    if (h != -1) {
        lq_unlink(l, h);
        locks[l].owner = h;
        th[h].state = K_READY;
        th[h].ready_seq = ++seq_ctr;
    } else {
        locks[l].owner = -1;
    }
}

/* Move waiters of condition c to the front of their lock's wait queue.
 * all != 0 moves every waiter (broadcast), otherwise only the one that
 * has been waiting longest (signal). Their relative FIFO order is kept.
 * A lock that was free hands ownership straight to its first moved
 * waiter, which becomes READY; the others stay BLOCKED and queued.      */
static void cond_wake(int c, int all)
{
    int tmp_head = -1, tmp_tail = -1;
    int free_before[K_MAX_LOCKS];
    int seen[K_MAX_LOCKS];
    int i, l;

    /* Detach the waiters from the condition queue, in FIFO order. */
    while (conds[c].head != -1) {
        int w = conds[c].head;

        cq_unlink(c, w);
        th[w].cq_prev = tmp_tail;
        th[w].cq_next = -1;
        if (tmp_tail == -1)
            tmp_head = w;
        else
            th[tmp_tail].cq_next = w;
        tmp_tail = w;
        if (!all)
            break;
    }
    if (tmp_head == -1)
        return;

    /* Snapshot, per involved lock, whether it was free before the move. */
    for (l = 0; l < K_MAX_LOCKS; l++) {
        seen[l] = 0;
        free_before[l] = 0;
    }
    for (i = tmp_head; i != -1; i = th[i].cq_next) {
        l = th[i].retry_lock;
        if (l >= 0 && l < K_MAX_LOCKS && locks[l].used && !seen[l]) {
            seen[l] = 1;
            free_before[l] = (locks[l].owner == -1 && locks[l].head == -1);
        }
    }

    /* Push every waiter to the front of its lock queue; walking the FIFO
     * list backwards preserves the waiters' relative order.              */
    i = tmp_tail;
    while (i != -1) {
        int prev = th[i].cq_prev;

        l = th[i].retry_lock;
        if (l >= 0 && l < K_MAX_LOCKS && locks[l].used)
            lq_push_head(l, i);
        i = prev;
    }

    /* A lock that was free passes directly to its first moved waiter. */
    for (l = 0; l < K_MAX_LOCKS; l++) {
        if (seen[l] && free_before[l] && locks[l].head != -1) {
            int h = locks[l].head;

            lq_unlink(l, h);
            locks[l].owner = h;
            th[h].state = K_READY;
            th[h].ready_seq = ++seq_ctr;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Threads.                                                            */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        th[i].state = K_UNUSED;
        th[i].fn = 0;
        th[i].arg = 0;
        th[i].ready_seq = 0;
        th[i].retry = R_NONE;
        th[i].retry_lock = -1;
        th[i].retry_cond = -1;
        th[i].join_target = -1;
        th[i].join_seq = 0;
        th[i].lq_prev = -1;
        th[i].lq_next = -1;
        th[i].cq_prev = -1;
        th[i].cq_next = -1;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].used = 0;
        locks[i].owner = -1;
        locks[i].head = -1;
        locks[i].tail = -1;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        conds[i].used = 0;
        conds[i].head = -1;
        conds[i].tail = -1;
    }
    cur = -1;
    seq_ctr = 0;
    join_ctr = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == 0)
        return K_TID_NONE;
    /* The slot of an exited (or never used) thread is reusable. */
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (th[i].state == K_UNUSED || th[i].state == K_EXITED) {
            th[i].state = K_READY;
            th[i].fn = fn;
            th[i].arg = arg;
            th[i].retry = R_NONE;
            th[i].retry_lock = -1;
            th[i].retry_cond = -1;
            th[i].join_target = -1;
            th[i].lq_prev = -1;
            th[i].lq_next = -1;
            th[i].cq_prev = -1;
            th[i].cq_next = -1;
            th[i].ready_seq = ++seq_ctr;
            return i;
        }
    }
    return K_TID_NONE;                    /* table full */
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return th[tid].state;
}

int k_current(void)
{
    return cur;
}

int k_run(int max_steps)
{
    int done = 0;
    int saved_cur = cur;

    if (max_steps < 0)
        return -1;
    while (done < max_steps) {
        int t = -1;
        unsigned long best = 0;
        int i;

        /* Longest-READY thread first; ties break to the lower tid. */
        for (i = 0; i < K_MAX_THREADS; i++) {
            if (th[i].state == K_READY &&
                (t == -1 || th[i].ready_seq < best)) {
                t = i;
                best = th[i].ready_seq;
            }
        }
        if (t == -1)
            break;      /* nothing READY: blocked threads stay blocked */
        cur = t;
        th[t].fn(th[t].arg);
        if (cur == t)                     /* the thread did not exit */
            cur = -1;
        if (th[t].state == K_READY)
            th[t].ready_seq = ++seq_ctr;  /* back of the READY queue */
        done++;
    }
    cur = saved_cur;
    return done;
}

void k_yield(void)
{
    if (cur < 0)
        return;                       /* no effect outside a step */
    th[cur].ready_seq = ++seq_ctr;    /* back of the READY queue  */
}

void k_exit(void)
{
    int t = cur;

    if (t < 0)
        return;                       /* no effect outside a step */
    th[t].state = K_EXITED;
    th[t].retry = R_NONE;
    th[t].retry_lock = -1;
    th[t].retry_cond = -1;
    th[t].join_target = -1;
    cur = -1;
    /* Wake every thread joined on this one, in the order they blocked. */
    for (;;) {
        int w = -1;
        int i;

        for (i = 0; i < K_MAX_THREADS; i++) {
            if (th[i].state == K_BLOCKED && th[i].retry == R_JOIN &&
                th[i].join_target == t &&
                (w == -1 || th[i].join_seq < th[w].join_seq))
                w = i;
        }
        if (w == -1)
            break;
        th[w].retry = R_NONE;
        th[w].join_target = -1;
        th[w].state = K_READY;
        th[w].ready_seq = ++seq_ctr;
    }
}

int k_join(int tid)
{
    int t = cur;

    if (t < 0)
        return -K_EINVAL;             /* needs a step context */
    if (tid < 0 || tid >= K_MAX_THREADS || th[tid].state == K_UNUSED)
        return -K_EINVAL;             /* unknown tid */
    if (tid == t)
        return -K_EINVAL;             /* joining the caller itself */
    if (th[tid].state == K_EXITED)
        return 0;                     /* target already gone */
    if (th[t].retry == R_JOIN && th[t].join_target == tid) {
        th[t].state = K_BLOCKED;      /* retried while still waiting */
        return K_PENDING;
    }
    th[t].retry = R_JOIN;
    th[t].join_target = tid;
    th[t].join_seq = ++join_ctr;
    th[t].state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* Locks.                                                              */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].used) {
            locks[i].used = 1;
            locks[i].owner = -1;
            locks[i].head = -1;
            locks[i].tail = -1;
            return i;
        }
    }
    return K_HANDLE_NONE;                 /* table full */
}

int k_lock_acquire(int lock)
{
    int t = cur;

    if (!lock_valid(lock))
        return -K_EINVAL;
    if (t < 0)
        return -K_EINVAL;             /* needs a step context */
    if (th[t].retry == R_LOCK && th[t].retry_lock == lock) {
        /* Retried after a hand-off: complete once we own the lock. */
        if (lock_take_if_free(lock, t)) {
            th[t].retry = R_NONE;
            th[t].retry_lock = -1;
            return 0;
        }
        th[t].state = K_BLOCKED;
        return K_PENDING;
    }
    if (lock_take_if_free(lock, t))
        return 0;
    /* Held or handed off: FIFO wait (a fresh call cannot be queued twice). */
    th[t].retry = R_LOCK;
    th[t].retry_lock = lock;
    lq_push_tail(lock, t);
    th[t].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (cur < 0)
        return -K_EINVAL;             /* needs a step context */
    if (locks[lock].owner != cur)
        return -K_EPERM;              /* not the owner: state unchanged */
    lock_release_internal(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (locks[lock].owner != -1 || locks[lock].head != -1)
        return -K_EBUSY;              /* owned or has waiters */
    locks[lock].used = 0;
    locks[lock].owner = -1;
    locks[lock].head = -1;
    locks[lock].tail = -1;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* Condition variables.                                                */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].used) {
            conds[i].used = 1;
            conds[i].head = -1;
            conds[i].tail = -1;
            return i;
        }
    }
    return K_HANDLE_NONE;                 /* table full */
}

int k_cond_wait(int cond, int lock)
{
    int t = cur;

    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;
    if (t < 0)
        return -K_EINVAL;             /* needs a step context */
    if (th[t].retry == R_COND && th[t].retry_cond == cond) {
        /* Retried after signal/broadcast: complete once we hold the lock. */
        int rl = th[t].retry_lock;

        if (rl >= 0 && rl < K_MAX_LOCKS && locks[rl].used &&
            locks[rl].owner == t) {
            th[t].retry = R_NONE;
            th[t].retry_lock = -1;
            th[t].retry_cond = -1;
            return 0;                 /* returns holding the lock */
        }
        th[t].state = K_BLOCKED;
        return K_PENDING;
    }
    if (locks[lock].owner != t)
        return -K_EINVAL;             /* caller must own the lock */
    /* First wait: queue on the condition, then release the lock
     * (handing it to the lock queue head, if any), then block.        */
    cq_push_tail(cond, t);
    th[t].retry = R_COND;
    th[t].retry_cond = cond;
    th[t].retry_lock = lock;
    lock_release_internal(lock);
    th[t].state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (conds[cond].head != -1)       /* no waiter: nothing, not remembered */
        cond_wake(cond, 0);
    return 0;
}

int k_cond_broadcast(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (conds[cond].head != -1)
        cond_wake(cond, 1);
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (conds[cond].head != -1)
        return -K_EBUSY;              /* has waiters */
    conds[cond].used = 0;
    conds[cond].head = -1;
    conds[cond].tail = -1;
    return 0;
}
