#include <string.h>

#include "kernel.h"

/* Internal wait reasons. */
#define WAIT_NONE 0
#define WAIT_LOCK 1   /* blocked in k_lock_acquire */
#define WAIT_COND 2   /* blocked in k_cond_wait (on cond list or lock queue) */
#define WAIT_JOIN 3   /* blocked in k_join */

typedef struct {
    int state;                  /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;
    int wait_type;
    int wait_lock;              /* lock handle for WAIT_LOCK / WAIT_COND */
    int wait_cond;              /* cond handle for WAIT_COND */
    int join_tid;               /* target tid for WAIT_JOIN */
    int in_ready;               /* 1 iff currently linked in ready_q */
} k_thread;

typedef struct {
    int used;
    int owner;                  /* tid or K_TID_NONE */
    int q[K_MAX_THREADS];       /* FIFO of tids waiting on this lock */
    int qlen;
} k_lock_obj;

typedef struct {
    int used;
    int w[K_MAX_THREADS];       /* FIFO of tids waiting on this cond */
    int wlen;
} k_cond_obj;

static k_thread   threads[K_MAX_THREADS];
static k_lock_obj locks[K_MAX_LOCKS];
static k_cond_obj conds[K_MAX_CONDS];

static int ready_q[K_MAX_THREADS];
static int ready_len;
static int join_q[K_MAX_THREADS];   /* FIFO of tids blocked in k_join */
static int join_len;
static int current_tid;

/* ---- ready queue helpers ---- */

static void ready_push(int tid)
{
    if (threads[tid].in_ready)
        return;
    ready_q[ready_len++] = tid;
    threads[tid].in_ready = 1;
}

static void ready_remove(int tid)
{
    int i, j;

    for (i = 0, j = 0; i < ready_len; i++) {
        if (ready_q[i] != tid)
            ready_q[j++] = ready_q[i];
    }
    ready_len = j;
    threads[tid].in_ready = 0;
}

static int ready_pop_front(void)
{
    int tid = ready_q[0];

    if (ready_len > 1)
        memmove(&ready_q[0], &ready_q[1], sizeof(int) * (ready_len - 1));
    ready_len--;
    threads[tid].in_ready = 0;
    return tid;
}

static void make_ready(int tid)
{
    threads[tid].state = K_READY;
    ready_push(tid);
}

static void make_blocked(int tid)
{
    threads[tid].state = K_BLOCKED;
    if (threads[tid].in_ready)
        ready_remove(tid);
}

static void wait_clear(int tid)
{
    k_thread *t = &threads[tid];

    t->wait_type = WAIT_NONE;
    t->wait_lock = K_HANDLE_NONE;
    t->wait_cond = K_HANDLE_NONE;
    t->join_tid  = K_TID_NONE;
}

/* ---- lock helpers ---- */

static int lock_valid(int lock)
{
    return lock >= 0 && lock < K_MAX_LOCKS && locks[lock].used;
}

static int cond_valid(int cond)
{
    return cond >= 0 && cond < K_MAX_CONDS && conds[cond].used;
}

/* Owner releases lock `l`: hand ownership directly to the longest-waiting
 * queued thread, or free the lock. The woken thread becomes READY. */
static void lock_handoff(int l)
{
    k_lock_obj *lk = &locks[l];

    if (lk->qlen == 0) {
        lk->owner = K_TID_NONE;
        return;
    }

    int w = lk->q[0];

    if (lk->qlen > 1)
        memmove(&lk->q[0], &lk->q[1], sizeof(int) * (lk->qlen - 1));
    lk->qlen--;
    lk->owner = w;
    make_ready(w);
}

/* ---- lifecycle ---- */

void k_init(void)
{
    memset(threads, 0, sizeof(threads));
    memset(locks, 0, sizeof(locks));
    memset(conds, 0, sizeof(conds));
    ready_len = 0;
    join_len = 0;
    current_tid = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == NULL)
        return K_TID_NONE;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            k_thread *t = &threads[i];

            t->fn = fn;
            t->arg = arg;
            wait_clear(i);
            t->in_ready = 0;
            make_ready(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return threads[tid].state;
}

int k_current(void)
{
    return current_tid;
}

int k_run(int max_steps)
{
    int steps = 0;

    if (max_steps < 0)
        return -1;

    while (steps < max_steps && ready_len > 0) {
        int tid = ready_pop_front();
        k_thread *t = &threads[tid];

        current_tid = tid;
        t->fn(t->arg);
        current_tid = K_TID_NONE;
        steps++;

        /* Normal return (and k_yield): go to the back of the READY queue.
         * Blocked/exited threads are not requeued. */
        if (t->state == K_READY && !t->in_ready)
            ready_push(tid);
    }
    return steps;
}

void k_yield(void)
{
    if (current_tid != K_TID_NONE)
        threads[current_tid].state = K_READY;
    /* Requeue to the back happens at the end of the current step. */
}

void k_exit(void)
{
    int tid = current_tid;
    int i, j;

    if (tid == K_TID_NONE)
        return;

    threads[tid].state = K_EXITED;
    if (threads[tid].in_ready)
        ready_remove(tid);
    wait_clear(tid);

    /* Wake every thread joining this one, in their FIFO join order. */
    for (i = 0, j = 0; i < join_len; i++) {
        int w = join_q[i];

        if (threads[w].state == K_BLOCKED &&
            threads[w].wait_type == WAIT_JOIN &&
            threads[w].join_tid == tid) {
            wait_clear(w);
            make_ready(w);
        } else {
            join_q[j++] = join_q[i];
        }
    }
    join_len = j;
}

int k_join(int tid)
{
    int t = current_tid;

    if (t == K_TID_NONE)
        return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS || threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (tid == t)
        return -K_EINVAL;
    if (threads[tid].state == K_EXITED)
        return 0;

    if (threads[t].wait_type != WAIT_JOIN) {
        threads[t].wait_type = WAIT_JOIN;
        threads[t].join_tid = tid;
        join_q[join_len++] = t;
        make_blocked(t);
    }
    return K_PENDING;
}

/* ---- locks ---- */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].used) {
            locks[i].used = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int t = current_tid;
    k_lock_obj *lk;

    if (t == K_TID_NONE || !lock_valid(lock))
        return -K_EINVAL;

    lk = &locks[lock];

    /* Fast path, or completion after a handoff (the thread was made owner
     * before it became READY again). */
    if (lk->owner == t) {
        if (threads[t].wait_type == WAIT_LOCK)
            wait_clear(t);
        return 0;
    }

    if (lk->owner == K_TID_NONE) {
        lk->owner = t;
        return 0;
    }

    /* Held by another thread: queue once, block, and retry on re-invocation. */
    if (threads[t].wait_type != WAIT_LOCK) {
        lk->q[lk->qlen++] = t;
        threads[t].wait_type = WAIT_LOCK;
        threads[t].wait_lock = lock;
        make_blocked(t);
    }
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int t = current_tid;
    k_lock_obj *lk;

    if (t == K_TID_NONE || !lock_valid(lock))
        return -K_EINVAL;

    lk = &locks[lock];
    if (lk->owner != t)
        return -K_EPERM;

    if (threads[t].wait_type == WAIT_LOCK && threads[t].wait_lock == lock)
        wait_clear(t);

    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    k_lock_obj *lk;

    if (!lock_valid(lock))
        return -K_EINVAL;

    lk = &locks[lock];
    if (lk->owner != K_TID_NONE || lk->qlen != 0)
        return -K_EBUSY;

    lk->used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return locks[lock].owner;
}

/* ---- condition variables ---- */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].used) {
            conds[i].used = 1;
            conds[i].wlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int t = current_tid;
    k_thread *th;
    k_cond_obj *cv;
    k_lock_obj *lk;

    if (t == K_TID_NONE || !cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;

    lk = &locks[lock];
    if (lk->owner != t)
        return -K_EINVAL;

    th = &threads[t];

    /* Re-invocation after being signalled: complete once the lock is owned
     * again; otherwise keep waiting for the handoff. */
    if (th->wait_type == WAIT_COND &&
        th->wait_cond == cond && th->wait_lock == lock) {
        if (lk->owner == t) {
            wait_clear(t);
            return 0;
        }
        make_blocked(t);
        return K_PENDING;
    }

    /* First entry: release the lock (with direct handoff), then block on
     * the condition. */
    lock_handoff(lock);

    cv = &conds[cond];
    cv->w[cv->wlen++] = t;
    th->wait_type = WAIT_COND;
    th->wait_cond = cond;
    th->wait_lock = lock;
    make_blocked(t);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    k_cond_obj *cv;
    k_lock_obj *lk;
    int w, l;

    if (!cond_valid(cond))
        return 0;

    cv = &conds[cond];
    if (cv->wlen == 0)
        return 0;

    /* Longest-waiting waiter. */
    w = cv->w[0];
    if (cv->wlen > 1)
        memmove(&cv->w[0], &cv->w[1], sizeof(int) * (cv->wlen - 1));
    cv->wlen--;

    /* Move it to the front of the lock's queue and make it READY. */
    l = threads[w].wait_lock;
    lk = &locks[l];
    if (lk->qlen > 0)
        memmove(&lk->q[1], &lk->q[0], sizeof(int) * lk->qlen);
    lk->q[0] = w;
    lk->qlen++;

    make_ready(w);
    return 0;
}

int k_cond_broadcast(int cond)
{
    k_cond_obj *cv;
    k_lock_obj *lk;
    int l, i;

    if (!cond_valid(cond))
        return 0;

    cv = &conds[cond];
    if (cv->wlen == 0)
        return 0;

    /* Move every waiter to the front of the lock's queue, preserving the
     * condition's FIFO order. */
    l = threads[cv->w[0]].wait_lock;
    lk = &locks[l];
    if (lk->qlen > 0)
        memmove(&lk->q[cv->wlen], &lk->q[0], sizeof(int) * lk->qlen);
    for (i = 0; i < cv->wlen; i++) {
        int w = cv->w[i];

        lk->q[i] = w;
        make_ready(w);
    }
    lk->qlen += cv->wlen;
    cv->wlen = 0;
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (conds[cond].wlen != 0)
        return -K_EBUSY;

    conds[cond].used = 0;
    return 0;
}
