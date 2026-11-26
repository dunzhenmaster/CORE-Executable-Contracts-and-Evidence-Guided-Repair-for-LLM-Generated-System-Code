#include "kernel.h"

/*
 * Deterministic cooperative kernel. All bookkeeping lives in the fixed tables
 * and static variables below: no allocator, no threads, no signals.
 */

enum { BL_NONE = 0, BL_LOCK = 1, BL_COND = 2, BL_JOIN = 3 };

typedef struct {
    int used;
    int state;                 /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;

    int block_type;            /* BL_* */
    int wait_lock;             /* lock handle for BL_LOCK / BL_COND        */
    int wait_cond;             /* cond handle for BL_COND                  */
    int cond_woken;            /* signalled/broadcast, waiting on lock     */
    int join_target;           /* target tid for BL_JOIN                   */

    int joiners[K_MAX_THREADS];
    int njoiners;

    int ready_seq;             /* order stamp while in the READY queue */
} thread_t;

typedef struct {
    int used;
    int owner;                 /* tid or K_TID_NONE */
    int q[K_MAX_THREADS];      /* FIFO of waiting tids */
    int n;
} lock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];      /* FIFO of waiting tids */
    int qlock[K_MAX_THREADS]; /* lock each waiter is waiting on */
    int n;
} cond_t;

static thread_t T[K_MAX_THREADS];
static lock_t   L[K_MAX_LOCKS];
static cond_t   C[K_MAX_CONDS];

static int ready[K_MAX_THREADS];
static int ready_n;
static int current_tid;
static int seq_counter;

/* ---------------- small table helpers ---------------- */

static int lock_valid(int l)
{
    return l >= 0 && l < K_MAX_LOCKS && L[l].used;
}

static int cond_valid(int c)
{
    return c >= 0 && c < K_MAX_CONDS && C[c].used;
}

static void ready_push(int tid)
{
    ready[ready_n] = tid;
    T[tid].ready_seq = seq_counter++;
    ready_n++;
}

/* Longest READY (smallest seq); ties broken by the lower tid. */
static int ready_pop(void)
{
    int best = 0;
    int i;
    for (i = 1; i < ready_n; i++) {
        if (T[ready[i]].ready_seq < T[ready[best]].ready_seq ||
            (T[ready[i]].ready_seq == T[ready[best]].ready_seq &&
             ready[i] < ready[best])) {
            best = i;
        }
    }
    int tid = ready[best];
    for (i = best; i + 1 < ready_n; i++)
        ready[i] = ready[i + 1];
    ready_n--;
    return tid;
}

static int lock_queue_contains(int l, int tid)
{
    int i;
    for (i = 0; i < L[l].n; i++)
        if (L[l].q[i] == tid)
            return 1;
    return 0;
}

static void lock_queue_push_back(int l, int tid)
{
    L[l].q[L[l].n++] = tid;
}

static void lock_queue_push_front(int l, int tid)
{
    int i;
    for (i = L[l].n; i > 0; i--)
        L[l].q[i] = L[l].q[i - 1];
    L[l].q[0] = tid;
    L[l].n++;
}

static int lock_queue_pop_front(int l)
{
    int tid = L[l].q[0];
    int i;
    for (i = 0; i + 1 < L[l].n; i++)
        L[l].q[i] = L[l].q[i + 1];
    L[l].n--;
    return tid;
}

/* §5.3: owner release hands ownership directly to the queue head. */
static void lock_handoff(int l)
{
    if (L[l].n > 0) {
        int next = lock_queue_pop_front(l);
        L[l].owner = next;
        T[next].state = K_READY;
        ready_push(next);
    } else {
        L[l].owner = K_TID_NONE;
    }
}

static void thread_clear_block(int tid)
{
    T[tid].block_type = BL_NONE;
    T[tid].wait_lock = K_HANDLE_NONE;
    T[tid].wait_cond = K_HANDLE_NONE;
    T[tid].cond_woken = 0;
    T[tid].join_target = K_TID_NONE;
}

/* ---------------- lifecycle ---------------- */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        int j;
        T[i].used = 0;
        T[i].state = K_UNUSED;
        T[i].fn = 0;
        T[i].arg = 0;
        T[i].block_type = BL_NONE;
        T[i].wait_lock = K_HANDLE_NONE;
        T[i].wait_cond = K_HANDLE_NONE;
        T[i].cond_woken = 0;
        T[i].join_target = K_TID_NONE;
        T[i].njoiners = 0;
        T[i].ready_seq = 0;
        for (j = 0; j < K_MAX_THREADS; j++)
            T[i].joiners[j] = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        L[i].used = 0;
        L[i].owner = K_TID_NONE;
        L[i].n = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        C[i].used = 0;
        C[i].n = 0;
    }
    ready_n = 0;
    current_tid = K_TID_NONE;
    seq_counter = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int tid;
    int i;

    if (fn == 0)
        return K_TID_NONE;

    for (tid = 0; tid < K_MAX_THREADS; tid++) {
        if (T[tid].state == K_UNUSED || T[tid].state == K_EXITED)
            break;
    }
    if (tid == K_MAX_THREADS)
        return K_TID_NONE;

    T[tid].used = 1;
    T[tid].state = K_READY;
    T[tid].fn = fn;
    T[tid].arg = arg;
    T[tid].block_type = BL_NONE;
    T[tid].wait_lock = K_HANDLE_NONE;
    T[tid].wait_cond = K_HANDLE_NONE;
    T[tid].cond_woken = 0;
    T[tid].join_target = K_TID_NONE;
    T[tid].njoiners = 0;
    for (i = 0; i < K_MAX_THREADS; i++)
        T[tid].joiners[i] = K_TID_NONE;

    ready_push(tid);
    return tid;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return T[tid].state;
}

int k_current(void)
{
    return current_tid;
}

int k_run(int max_steps)
{
    int executed = 0;

    if (max_steps < 0)
        return -1;

    while (executed < max_steps && ready_n > 0) {
        int tid = ready_pop();
        int state_after;

        current_tid = tid;
        T[tid].fn(T[tid].arg);
        current_tid = K_TID_NONE;
        executed++;

        state_after = T[tid].state;
        if (state_after == K_READY) {
            /* Normal return or k_yield(): back of the READY queue. */
            ready_push(tid);
        }
        /* BLOCKED: parked in a lock/cond/join queue. EXITED: never again. */
    }
    return executed;
}

void k_yield(void)
{
    /*
     * The running thread is never in the READY queue during its step; the run
     * loop re-enqueues it at the back when the function returns. Outside a
     * step the call has no effect, so there is nothing to do here.
     */
}

void k_exit(void)
{
    int tid;
    int i;

    if (current_tid == K_TID_NONE)
        return;

    tid = current_tid;
    T[tid].state = K_EXITED;

    /* Wake every joiner, in the order in which they joined (§3). */
    for (i = 0; i < T[tid].njoiners; i++) {
        int j = T[tid].joiners[i];
        thread_clear_block(j);
        T[j].state = K_READY;
        ready_push(j);
    }
    T[tid].njoiners = 0;
}

int k_join(int tid)
{
    int cur = current_tid;

    /* §14: join requires a step context, even when the target exited. */
    if (cur == K_TID_NONE)
        return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS || T[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (tid == cur)
        return -K_EINVAL;
    if (T[tid].state == K_EXITED)
        return 0;

    T[cur].state = K_BLOCKED;
    T[cur].block_type = BL_JOIN;
    T[cur].join_target = tid;
    T[tid].joiners[T[tid].njoiners++] = cur;
    return K_PENDING;
}

/* ---------------- locks ---------------- */

int k_lock_create(void)
{
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!L[i].used) {
            L[i].used = 1;
            L[i].owner = K_TID_NONE;
            L[i].n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int cur = current_tid;

    if (cur == K_TID_NONE || !lock_valid(lock))
        return -K_EINVAL;

    if (L[lock].owner == cur) {
        /* Retry after a direct handoff: the acquire now completes. */
        if (T[cur].block_type == BL_LOCK)
            thread_clear_block(cur);
        return 0;
    }

    if (L[lock].owner == K_TID_NONE) {
        /* Free lock: a running thread is never queued, so no overtaking. */
        L[lock].owner = cur;
        return 0;
    }

    /* Held by another thread: queue once, FIFO, and block. */
    if (!lock_queue_contains(lock, cur)) {
        lock_queue_push_back(lock, cur);
        T[cur].state = K_BLOCKED;
        T[cur].block_type = BL_LOCK;
        T[cur].wait_lock = lock;
    }
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int cur = current_tid;

    if (cur == K_TID_NONE || !lock_valid(lock))
        return -K_EINVAL;
    if (L[lock].owner != cur)
        return -K_EPERM;

    if (T[cur].block_type == BL_LOCK && T[cur].wait_lock == lock)
        thread_clear_block(cur);

    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (L[lock].owner != K_TID_NONE || L[lock].n > 0)
        return -K_EBUSY;
    L[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return L[lock].owner;
}

/* ---------------- condition variables ---------------- */

int k_cond_create(void)
{
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!C[i].used) {
            C[i].used = 1;
            C[i].n = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int cur = current_tid;

    if (cur == K_TID_NONE || !cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;
    if (L[lock].owner != cur)
        return -K_EINVAL; /* state unchanged */

    /* Woken by signal/broadcast and now holding the lock: wait completes. */
    if (T[cur].block_type == BL_COND && T[cur].cond_woken &&
        T[cur].wait_cond == cond) {
        thread_clear_block(cur);
        return 0;
    }

    /* First wait: join the condition's FIFO, then release the lock. */
    C[cond].q[C[cond].n] = cur;
    C[cond].qlock[C[cond].n] = lock;
    C[cond].n++;

    T[cur].state = K_BLOCKED;
    T[cur].block_type = BL_COND;
    T[cur].wait_cond = cond;
    T[cur].wait_lock = lock;
    T[cur].cond_woken = 0;

    lock_handoff(lock);
    return K_PENDING;
}

/* Move one waiter, popped from the condition queue, onto its lock. */
static void cond_dispatch_one(int tid, int lock)
{
    T[tid].cond_woken = 1;

    if (L[lock].owner == K_TID_NONE) {
        /* Free lock: take it immediately, become READY (do not queue). */
        L[lock].owner = tid;
        T[tid].state = K_READY;
        ready_push(tid);
    } else {
        lock_queue_push_front(lock, tid);
        /* Stays K_BLOCKED until the lock is handed over. */
    }
}

int k_cond_signal(int cond)
{
    int tid;
    int lock;
    int i;

    if (!cond_valid(cond))
        return -K_EINVAL;
    if (C[cond].n == 0)
        return 0; /* no waiter: nothing remembered */

    tid = C[cond].q[0];
    lock = C[cond].qlock[0];
    for (i = 0; i + 1 < C[cond].n; i++) {
        C[cond].q[i] = C[cond].q[i + 1];
        C[cond].qlock[i] = C[cond].qlock[i + 1];
    }
    C[cond].n--;

    cond_dispatch_one(tid, lock);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int tmp_tid[K_MAX_THREADS];
    int tmp_lock[K_MAX_THREADS];
    int ntmp = 0;
    int seen[K_MAX_LOCKS];
    int i;
    int j;
    int k;

    if (!cond_valid(cond))
        return -K_EINVAL;
    if (C[cond].n == 0)
        return 0;

    /* Snapshot every waiter in FIFO order, emptying the condition queue. */
    while (C[cond].n > 0) {
        tmp_tid[ntmp] = C[cond].q[0];
        tmp_lock[ntmp] = C[cond].qlock[0];
        for (i = 0; i + 1 < C[cond].n; i++) {
            C[cond].q[i] = C[cond].q[i + 1];
            C[cond].qlock[i] = C[cond].qlock[i + 1];
        }
        C[cond].n--;
        ntmp++;
    }

    for (i = 0; i < K_MAX_LOCKS; i++)
        seen[i] = 0;

    /*
     * One splice per distinct lock (first-appearance order): all of that
     * lock's broadcast waiters, in their FIFO relative order, go to the
     * front of the lock queue ahead of its previous contents (§11).
     */
    for (i = 0; i < ntmp; i++) {
        int lock = tmp_lock[i];
        int group[K_MAX_THREADS];
        int g = 0;
        int old_n;

        if (seen[lock])
            continue;
        seen[lock] = 1;

        for (j = 0; j < ntmp; j++) {
            if (tmp_lock[j] == lock) {
                group[g++] = tmp_tid[j];
                T[tmp_tid[j]].cond_woken = 1;
            }
        }

        old_n = L[lock].n;
        for (k = old_n - 1; k >= 0; k--)
            L[lock].q[k + g] = L[lock].q[k];
        for (k = 0; k < g; k++)
            L[lock].q[k] = group[k];
        L[lock].n = old_n + g;
    }

    /*
     * For every affected lock that is free, only its new queue head acquires
     * immediately and becomes READY; the rest stay blocked in FIFO order.
     */
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (seen[i] && L[i].owner == K_TID_NONE && L[i].n > 0) {
            int head = lock_queue_pop_front(i);
            L[i].owner = head;
            T[head].state = K_READY;
            ready_push(head);
        }
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (C[cond].n > 0)
        return -K_EBUSY;
    C[cond].used = 0;
    return 0;
}
