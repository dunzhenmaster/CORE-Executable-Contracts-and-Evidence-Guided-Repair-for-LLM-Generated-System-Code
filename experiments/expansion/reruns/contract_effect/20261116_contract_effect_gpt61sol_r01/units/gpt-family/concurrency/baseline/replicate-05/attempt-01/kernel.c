#include "kernel.h"

/* Queues contain thread ids, and never allocate storage dynamically. */
typedef struct {
    int ids[K_MAX_THREADS];
    int count;
} queue;

enum wait_kind {
    WAIT_NONE, WAIT_LOCK, WAIT_COND, WAIT_RELOCK, COND_COMPLETE,
    WAIT_JOIN, JOIN_COMPLETE
};

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    enum wait_kind waiting;
    int lock;
    int cond;
    int target;
    queue joiners;
} thread_entry;

typedef struct {
    int used;
    int owner;
    queue waiters;
} lock_entry;

typedef struct {
    int used;
    queue waiters;
} cond_entry;

static thread_entry threads[K_MAX_THREADS];
static lock_entry locks[K_MAX_LOCKS];
static cond_entry conds[K_MAX_CONDS];
static queue ready;
static int current = K_TID_NONE;
static int running;

static int valid_tid(int tid)
{
    return tid >= 0 && tid < K_MAX_THREADS &&
           threads[tid].state != K_UNUSED;
}

static int valid_lock(int lock)
{
    return lock >= 0 && lock < K_MAX_LOCKS && locks[lock].used;
}

static int valid_cond(int cond)
{
    return cond >= 0 && cond < K_MAX_CONDS && conds[cond].used;
}

static int caller_ready(void)
{
    return valid_tid(current) && threads[current].state == K_READY;
}

static int queue_index(const queue *q, int tid)
{
    int i;
    for (i = 0; i < q->count; ++i)
        if (q->ids[i] == tid)
            return i;
    return -1;
}

static void queue_remove(queue *q, int tid)
{
    int i = queue_index(q, tid);
    if (i < 0)
        return;
    for (; i + 1 < q->count; ++i)
        q->ids[i] = q->ids[i + 1];
    --q->count;
}

static void queue_insert(queue *q, int tid, int position)
{
    int i;
    if (queue_index(q, tid) >= 0 || q->count >= K_MAX_THREADS)
        return;
    for (i = q->count; i > position; --i)
        q->ids[i] = q->ids[i - 1];
    q->ids[position] = tid;
    ++q->count;
}

static void queue_push(queue *q, int tid)
{
    queue_insert(q, tid, q->count);
}

static int queue_pop(queue *q)
{
    int tid;
    if (q->count == 0)
        return K_TID_NONE;
    tid = q->ids[0];
    queue_remove(q, tid);
    return tid;
}

static void make_ready(int tid)
{
    threads[tid].state = K_READY;
    queue_push(&ready, tid);
}

static void block_current(void)
{
    queue_remove(&ready, current);
    threads[current].state = K_BLOCKED;
}

/* Transfer ownership before making a waiter runnable. */
static void grant_next(int lock)
{
    int tid = queue_pop(&locks[lock].waiters);
    locks[lock].owner = tid;
    if (tid != K_TID_NONE) {
        if (threads[tid].waiting == WAIT_RELOCK)
            threads[tid].waiting = COND_COMPLETE;
        else
            threads[tid].waiting = WAIT_NONE;
        make_ready(tid);
    }
}

void k_init(void)
{
    int i;
    ready.count = 0;
    current = K_TID_NONE;
    running = 0;
    for (i = 0; i < K_MAX_THREADS; ++i) {
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].state = K_UNUSED;
        threads[i].waiting = WAIT_NONE;
        threads[i].lock = K_HANDLE_NONE;
        threads[i].cond = K_HANDLE_NONE;
        threads[i].target = K_TID_NONE;
        threads[i].joiners.count = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        locks[i].used = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].waiters.count = 0;
    }
    for (i = 0; i < K_MAX_CONDS; ++i) {
        conds[i].used = 0;
        conds[i].waiters.count = 0;
    }
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int tid;
    if (fn == NULL)
        return K_TID_NONE;
    for (tid = 0; tid < K_MAX_THREADS; ++tid) {
        if (tid != current && (threads[tid].state == K_UNUSED ||
                               threads[tid].state == K_EXITED)) {
            threads[tid].fn = fn;
            threads[tid].arg = arg;
            threads[tid].waiting = WAIT_NONE;
            threads[tid].lock = K_HANDLE_NONE;
            threads[tid].cond = K_HANDLE_NONE;
            threads[tid].target = K_TID_NONE;
            threads[tid].joiners.count = 0;
            make_ready(tid);
            return tid;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    return valid_tid(tid) ? threads[tid].state : K_UNUSED;
}

int k_current(void)
{
    return current;
}

int k_run(int max_steps)
{
    int steps = 0;
    if (max_steps < 0 || running)
        return -1;
    running = 1;
    while (steps < max_steps && ready.count != 0) {
        int tid = queue_pop(&ready);
        current = tid;
        threads[tid].fn(threads[tid].arg);
        ++steps;
        if (threads[tid].state == K_READY)
            queue_push(&ready, tid);
        current = K_TID_NONE;
    }
    running = 0;
    return steps;
}

void k_yield(void)
{
    if (caller_ready()) {
        queue_remove(&ready, current);
        queue_push(&ready, current);
    }
}

void k_exit(void)
{
    int i, tid;
    if (!caller_ready())
        return;
    queue_remove(&ready, current);
    threads[current].state = K_EXITED;
    threads[current].waiting = WAIT_NONE;
    /* A terminated thread cannot retain resources indefinitely. */
    for (i = 0; i < K_MAX_LOCKS; ++i)
        if (locks[i].used && locks[i].owner == current)
            grant_next(i);
    while ((tid = queue_pop(&threads[current].joiners)) != K_TID_NONE) {
        threads[tid].waiting = JOIN_COMPLETE;
        make_ready(tid);
    }
}

int k_join(int tid)
{
    thread_entry *t;
    if (!caller_ready() || tid == current || !valid_tid(tid))
        return -K_EINVAL;
    t = &threads[current];
    /* Completion belongs to the old target even if its slot was reused. */
    if (t->waiting == JOIN_COMPLETE && t->target == tid) {
        t->waiting = WAIT_NONE;
        t->target = K_TID_NONE;
        return 0;
    }
    if (threads[tid].state == K_EXITED)
        return 0;
    t->waiting = WAIT_JOIN;
    t->target = tid;
    queue_push(&threads[tid].joiners, current);
    block_current();
    return K_PENDING;
}

int k_lock_create(void)
{
    int i;
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        if (!locks[i].used) {
            locks[i].used = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].waiters.count = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    if (!valid_lock(lock) || !caller_ready())
        return -K_EINVAL;
    if (locks[lock].owner == current)
        return 0;
    if (locks[lock].owner == K_TID_NONE) {
        locks[lock].owner = current;
        return 0;
    }
    threads[current].waiting = WAIT_LOCK;
    threads[current].lock = lock;
    queue_push(&locks[lock].waiters, current);
    block_current();
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!valid_lock(lock))
        return -K_EINVAL;
    if (!caller_ready() || locks[lock].owner != current)
        return -K_EPERM;
    grant_next(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    int i;
    if (!valid_lock(lock))
        return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].waiters.count != 0)
        return -K_EBUSY;
    /* Condition sleepers still need this lock in order to finish waiting. */
    for (i = 0; i < K_MAX_THREADS; ++i)
        if (threads[i].state == K_BLOCKED &&
            threads[i].waiting == WAIT_COND && threads[i].lock == lock)
            return -K_EBUSY;
    locks[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    return valid_lock(lock) ? locks[lock].owner : K_TID_NONE;
}

int k_cond_create(void)
{
    int i;
    for (i = 0; i < K_MAX_CONDS; ++i) {
        if (!conds[i].used) {
            conds[i].used = 1;
            conds[i].waiters.count = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    thread_entry *t;
    if (!caller_ready() || !valid_cond(cond) || !valid_lock(lock))
        return -K_EINVAL;
    t = &threads[current];
    if (locks[lock].owner != current)
        return -K_EINVAL;
    /* Retrying a completed wait consumes its completion, not a new wait. */
    if (t->waiting == COND_COMPLETE && t->cond == cond && t->lock == lock) {
        t->waiting = WAIT_NONE;
        t->cond = K_HANDLE_NONE;
        t->lock = K_HANDLE_NONE;
        return 0;
    }
    t->waiting = WAIT_COND;
    t->cond = cond;
    t->lock = lock;
    queue_push(&conds[cond].waiters, current);
    block_current();
    grant_next(lock);
    return K_PENDING;
}

/* Place one signalled waiter ahead of ordinary lock waiters. The insertion
 * position lets a broadcast preserve FIFO order within each lock's batch. */
static int signal_waiter(int tid, int position)
{
    int lock = threads[tid].lock;
    threads[tid].waiting = WAIT_RELOCK;
    if (locks[lock].owner == K_TID_NONE) {
        locks[lock].owner = tid;
        threads[tid].waiting = COND_COMPLETE;
        make_ready(tid);
        return position;
    }
    queue_insert(&locks[lock].waiters, tid, position);
    return position + 1;
}

int k_cond_signal(int cond)
{
    int tid;
    if (!valid_cond(cond))
        return -K_EINVAL;
    tid = queue_pop(&conds[cond].waiters);
    if (tid != K_TID_NONE)
        (void)signal_waiter(tid, 0);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int positions[K_MAX_LOCKS] = {0};
    int tid;
    if (!valid_cond(cond))
        return -K_EINVAL;
    while ((tid = queue_pop(&conds[cond].waiters)) != K_TID_NONE) {
        int lock = threads[tid].lock;
        positions[lock] = signal_waiter(tid, positions[lock]);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!valid_cond(cond))
        return -K_EINVAL;
    if (conds[cond].waiters.count != 0)
        return -K_EBUSY;
    conds[cond].used = 0;
    return 0;
}
