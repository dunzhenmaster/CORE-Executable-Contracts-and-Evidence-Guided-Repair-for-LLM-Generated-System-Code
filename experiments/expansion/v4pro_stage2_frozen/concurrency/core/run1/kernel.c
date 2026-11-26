/*
 * kernel.c -- deterministic cooperative kernel, single-threaded and fixed-table.
 *
 * Contract-first implementation of the model declared in kernel.h:
 * the caller drives the system with k_run(), and one step invokes one READY
 * thread's function exactly once.  Locks and condition variables provide the
 * only synchronisation, with FIFO wait queues, direct ownership hand-off and
 * no lost wakeups.  No system allocator, no threads, no signals, no atomics:
 * all bookkeeping lives in fixed tables and in statics owned by the kernel.
 */

#include "kernel.h"

#define K_RUNNING 4   /* internal: the thread is executing its step right now */

enum {
    BLK_NONE = 0,
    BLK_LOCK = 1,   /* queued on a lock, retrying k_lock_acquire */
    BLK_COND = 2,   /* queued on a condition variable */
    BLK_JOIN = 3    /* waiting in k_join(tid) */
};

typedef struct {
    k_thread_fn fn;
    void       *arg;
    int         state;     /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED / K_RUNNING */
    int         ready_seq; /* age of READY state: smaller = READY longer */
    int         join_seq;  /* order in which this thread entered k_join */
    int         block_kind;
    int         target;    /* lock / cond / join target, per block_kind */
    int         wake_cond; /* cond whose k_cond_wait completes on retry, or -1 */
    int         wait_lock; /* lock recorded by k_cond_wait */
} thread_t;

typedef struct {
    int in_use;
    int owner;             /* tid, or K_TID_NONE */
    int q[K_MAX_THREADS];
    int head;
    int len;
} lock_t;

typedef struct {
    int in_use;
    int q[K_MAX_THREADS];
    int head;
    int len;
} cond_t;

static thread_t th[K_MAX_THREADS];
static lock_t   locks[K_MAX_LOCKS];
static cond_t   conds[K_MAX_CONDS];

static int seq_counter;
static int cur_tid = K_TID_NONE;
static int step_depth;

static int next_seq(void) { return ++seq_counter; }

static void q_push_back(int q[K_MAX_THREADS], int *head, int *len, int tid) {
    q[(*head + *len) % K_MAX_THREADS] = tid;
    (*len)++;
}

static int q_pop_front(int q[K_MAX_THREADS], int *head, int *len) {
    int t = q[*head];
    *head = (*head + 1) % K_MAX_THREADS;
    (*len)--;
    return t;
}

static void q_push_front(int q[K_MAX_THREADS], int *head, int *len, int tid) {
    *head = (*head - 1 + K_MAX_THREADS) % K_MAX_THREADS;
    q[*head] = tid;
    (*len)++;
}

static int q_remove(int q[K_MAX_THREADS], int *head, int *len, int tid) {
    int i, j;
    for (i = 0; i < *len; i++) {
        if (q[(*head + i) % K_MAX_THREADS] == tid) {
            for (j = i + 1; j < *len; j++) {
                q[(*head + j - 1) % K_MAX_THREADS] = q[(*head + j) % K_MAX_THREADS];
            }
            (*len)--;
            return 1;
        }
    }
    return 0;
}

static int lock_valid(int l) {
    return l >= 0 && l < K_MAX_LOCKS && locks[l].in_use;
}

static int cond_valid(int c) {
    return c >= 0 && c < K_MAX_CONDS && conds[c].in_use;
}

/* Contract 5.3: hand ownership to the queue head (it becomes READY and its
 * acquire retry will return 0), or clear the owner when nobody waits. */
static void transfer_lock(int l) {
    lock_t *lk = &locks[l];
    if (lk->len > 0) {
        int h = q_pop_front(lk->q, &lk->head, &lk->len);
        lk->owner = h;
        th[h].block_kind = BLK_NONE;
        th[h].target = -1;
        th[h].state = K_READY;
        th[h].ready_seq = next_seq();
    } else {
        lk->owner = K_TID_NONE;
    }
}

/* Contract 2: the READY thread that has been READY the longest runs next
 * (FIFO); ties in age are broken by the lower tid. */
static int pick_ready(void) {
    int i, best = -1, best_seq = 0;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (th[i].state == K_READY && (best < 0 || th[i].ready_seq < best_seq)) {
            best = i;
            best_seq = th[i].ready_seq;
        }
    }
    return best;
}

void k_init(void) {
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        th[i].fn = NULL;
        th[i].arg = NULL;
        th[i].state = K_UNUSED;
        th[i].ready_seq = 0;
        th[i].join_seq = 0;
        th[i].block_kind = BLK_NONE;
        th[i].target = -1;
        th[i].wake_cond = -1;
        th[i].wait_lock = -1;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].in_use = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].head = 0;
        locks[i].len = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        conds[i].in_use = 0;
        conds[i].head = 0;
        conds[i].len = 0;
    }
    seq_counter = 0;
    cur_tid = K_TID_NONE;
    step_depth = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int i;
    if (fn == NULL) return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (th[i].state == K_UNUSED || th[i].state == K_EXITED) {
            th[i].fn = fn;
            th[i].arg = arg;
            th[i].state = K_READY;
            th[i].ready_seq = next_seq();
            th[i].join_seq = 0;
            th[i].block_kind = BLK_NONE;
            th[i].target = -1;
            th[i].wake_cond = -1;
            th[i].wait_lock = -1;
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    int s;
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    s = th[tid].state;
    return s == K_RUNNING ? K_READY : s;
}

int k_current(void) { return cur_tid; }

int k_run(int max_steps) {
    int steps = 0;
    if (max_steps < 0) return -1;
    while (steps < max_steps) {
        int tid = pick_ready();
        thread_t *t;
        int saved_cur;
        if (tid < 0) break;
        t = &th[tid];
        t->state = K_RUNNING;
        saved_cur = cur_tid;
        cur_tid = tid;
        step_depth++;
        t->fn(t->arg);
        step_depth--;
        cur_tid = saved_cur;
        steps++;
        if (t->state == K_RUNNING) {
            t->state = K_READY;
            t->ready_seq = next_seq();
        }
    }
    return steps;
}

void k_yield(void) {
    thread_t *me;
    if (step_depth <= 0) return;
    me = &th[cur_tid];
    if (me->state == K_RUNNING || me->state == K_READY) {
        me->state = K_READY;
        me->ready_seq = next_seq();
    }
}

void k_exit(void) {
    thread_t *me;
    int best;
    if (step_depth <= 0) return;
    me = &th[cur_tid];
    /* A misbehaving thread may have blocked itself earlier in this step and
     * kept running; take it out of any queue so it is never invoked again. */
    if (me->block_kind == BLK_LOCK && lock_valid(me->target)) {
        (void)q_remove(locks[me->target].q, &locks[me->target].head,
                       &locks[me->target].len, cur_tid);
    } else if (me->block_kind == BLK_COND && cond_valid(me->target)) {
        (void)q_remove(conds[me->target].q, &conds[me->target].head,
                       &conds[me->target].len, cur_tid);
    }
    me->state = K_EXITED;
    me->block_kind = BLK_NONE;
    me->target = -1;
    /* Contract 3: wake every thread blocked in k_join(cur), in join order. */
    for (;;) {
        int i;
        best = -1;
        for (i = 0; i < K_MAX_THREADS; i++) {
            if (th[i].state == K_BLOCKED && th[i].block_kind == BLK_JOIN &&
                th[i].target == cur_tid) {
                if (best < 0 || th[i].join_seq < th[best].join_seq) best = i;
            }
        }
        if (best < 0) break;
        th[best].state = K_READY;
        th[best].block_kind = BLK_NONE;
        th[best].target = -1;
        th[best].ready_seq = next_seq();
    }
}

int k_join(int tid) {
    thread_t *me;
    if (step_depth <= 0) return -K_EINVAL;
    if (tid < 0 || tid >= K_MAX_THREADS) return -K_EINVAL;
    if (tid == cur_tid) return -K_EINVAL;
    if (th[tid].state == K_UNUSED) return -K_EINVAL;
    if (th[tid].state == K_EXITED) return 0;
    me = &th[cur_tid];
    if (me->state == K_BLOCKED) return K_PENDING; /* stray call after blocking */
    me->state = K_BLOCKED;
    me->block_kind = BLK_JOIN;
    me->target = tid;
    me->join_seq = next_seq();
    return K_PENDING;
}

int k_lock_create(void) {
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].in_use) {
            locks[i].in_use = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].head = 0;
            locks[i].len = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    lock_t *lk;
    thread_t *me;
    if (step_depth <= 0) return -K_EINVAL;
    if (!lock_valid(lock)) return -K_EINVAL;
    lk = &locks[lock];
    me = &th[cur_tid];
    if (lk->owner == cur_tid) return 0;        /* already owner: retry completes */
    if (me->state == K_BLOCKED) return K_PENDING; /* stray call after blocking */
    if (lk->owner == K_TID_NONE) {
        lk->owner = cur_tid;
        return 0;
    }
    q_push_back(lk->q, &lk->head, &lk->len, cur_tid);
    me->state = K_BLOCKED;
    me->block_kind = BLK_LOCK;
    me->target = lock;
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (step_depth <= 0) return -K_EINVAL;
    if (!lock_valid(lock)) return -K_EINVAL;
    if (locks[lock].owner != cur_tid) return -K_EPERM;
    transfer_lock(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (!lock_valid(lock)) return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].len > 0) return -K_EBUSY;
    locks[lock].in_use = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_valid(lock)) return K_TID_NONE;
    return locks[lock].owner;
}

int k_cond_create(void) {
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].in_use) {
            conds[i].in_use = 1;
            conds[i].head = 0;
            conds[i].len = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    thread_t *me;
    if (step_depth <= 0) return -K_EINVAL;
    if (!cond_valid(cond)) return -K_EINVAL;
    if (!lock_valid(lock)) return -K_EINVAL;
    me = &th[cur_tid];
    if (me->wake_cond == cond && locks[lock].owner == cur_tid) {
        /* Contract 6.9: woken by signal/broadcast and re-holding the lock --
         * the retry completes and returns with the lock owned. */
        me->wake_cond = -1;
        return 0;
    }
    if (me->state == K_BLOCKED) return K_PENDING; /* stray call after blocking */
    if (locks[lock].owner != cur_tid) return -K_EINVAL; /* must hold the lock */
    me->wait_lock = lock;
    q_push_back(conds[cond].q, &conds[cond].head, &conds[cond].len, cur_tid);
    transfer_lock(lock);
    me->state = K_BLOCKED;
    me->block_kind = BLK_COND;
    me->target = cond;
    return K_PENDING;
}

int k_cond_signal(int cond) {
    cond_t *c;
    lock_t *lk;
    thread_t *tw;
    int w, lk_handle;
    if (!cond_valid(cond)) return -K_EINVAL;
    c = &conds[cond];
    if (c->len == 0) return 0;   /* nothing to do, nothing remembered */
    w = q_pop_front(c->q, &c->head, &c->len);
    tw = &th[w];
    tw->wake_cond = cond;
    lk_handle = tw->wait_lock;
    tw->block_kind = BLK_LOCK;
    tw->target = lk_handle;
    if (lock_valid(lk_handle)) {
        lk = &locks[lk_handle];
        q_push_front(lk->q, &lk->head, &lk->len, w);
        if (lk->owner == K_TID_NONE) {
            /* Contract 6.10: lock free -- acquire it now and become READY. */
            lk->owner = w;
            (void)q_pop_front(lk->q, &lk->head, &lk->len);
            tw->block_kind = BLK_NONE;
            tw->state = K_READY;
            tw->ready_seq = next_seq();
        }
    } else {
        /* Recorded lock is gone (destroyed while waiting); wake it anyway. */
        tw->block_kind = BLK_NONE;
        tw->state = K_READY;
        tw->ready_seq = next_seq();
    }
    return 0;
}

int k_cond_broadcast(int cond) {
    cond_t *c;
    int n, i;
    int w[K_MAX_THREADS];
    int heads[K_MAX_THREADS];
    int nh = 0;
    if (!cond_valid(cond)) return -K_EINVAL;
    c = &conds[cond];
    n = c->len;
    for (i = 0; i < n; i++) w[i] = q_pop_front(c->q, &c->head, &c->len);
    /* Contract 6.11: move every waiter to the front of its lock's queue,
     * preserving the waiters' relative FIFO order -- push in reverse FIFO
     * order so the oldest lands at the very front. */
    for (i = n - 1; i >= 0; i--) {
        thread_t *tw = &th[w[i]];
        int lk = tw->wait_lock;
        tw->wake_cond = cond;
        tw->block_kind = BLK_LOCK;
        tw->target = lk;
        if (lock_valid(lk)) {
            q_push_front(locks[lk].q, &locks[lk].head, &locks[lk].len, w[i]);
        } else {
            heads[nh++] = w[i];
        }
    }
    /* Contract 6.11: if a lock is free, only the head of its queue takes
     * ownership now; everyone else stays K_BLOCKED in the queue. */
    for (i = 0; i < n; i++) {
        thread_t *tw = &th[w[i]];
        int lk = tw->wait_lock;
        if (!lock_valid(lk)) continue;
        if (locks[lk].owner == K_TID_NONE && locks[lk].len > 0 &&
            locks[lk].q[locks[lk].head] == w[i]) {
            locks[lk].owner = w[i];
            (void)q_pop_front(locks[lk].q, &locks[lk].head, &locks[lk].len);
            th[w[i]].block_kind = BLK_NONE;
            heads[nh++] = w[i];
        }
    }
    /* All heads became READY at the same instant: they share one age and the
     * tie is broken by the lower tid (contract 2). */
    if (nh > 0) {
        int s = next_seq();
        for (i = 0; i < nh; i++) {
            th[heads[i]].state = K_READY;
            th[heads[i]].ready_seq = s;
        }
    }
    return 0;
}

int k_cond_destroy(int cond) {
    if (!cond_valid(cond)) return -K_EINVAL;
    if (conds[cond].len > 0) return -K_EBUSY;
    conds[cond].in_use = 0;
    return 0;
}
