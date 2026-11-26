#include "kernel.h"

/* All queues are bounded by the number of thread slots. */
typedef struct {
    int tid[K_MAX_THREADS];
    int count;
} queue;

enum wait_kind {
    WAIT_NONE, WAIT_LOCK, WAIT_COND, WAIT_RELOCK, WAIT_JOIN, JOIN_DONE
};

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
    enum wait_kind wait;
    int object;
    int lock;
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

static int queue_contains(const queue *q, int tid)
{
    int i;
    for (i = 0; i < q->count; ++i)
        if (q->tid[i] == tid)
            return 1;
    return 0;
}

static void queue_remove(queue *q, int tid)
{
    int i, j;
    for (i = 0; i < q->count; ++i) {
        if (q->tid[i] == tid) {
            for (j = i + 1; j < q->count; ++j)
                q->tid[j - 1] = q->tid[j];
            --q->count;
            return;
        }
    }
}

static void queue_back(queue *q, int tid)
{
    if (!queue_contains(q, tid) && q->count < K_MAX_THREADS)
        q->tid[q->count++] = tid;
}

static void queue_front(queue *q, int tid)
{
    int i;
    if (queue_contains(q, tid) || q->count >= K_MAX_THREADS)
        return;
    for (i = q->count; i > 0; --i)
        q->tid[i] = q->tid[i - 1];
    q->tid[0] = tid;
    ++q->count;
}

static int queue_pop(queue *q)
{
    int tid;
    if (q->count == 0)
        return K_TID_NONE;
    tid = q->tid[0];
    queue_remove(q, tid);
    return tid;
}

static int valid_lock(int lock)
{
    return lock >= 0 && lock < K_MAX_LOCKS && locks[lock].used;
}

static int valid_cond(int cond)
{
    return cond >= 0 && cond < K_MAX_CONDS && conds[cond].used;
}

static int in_step(void)
{
    return current >= 0 && current < K_MAX_THREADS &&
           threads[current].state == K_READY;
}

static void make_ready(int tid)
{
    threads[tid].state = K_READY;
    queue_back(&ready, tid);
}

static void block_current(void)
{
    queue_remove(&ready, current);
    threads[current].state = K_BLOCKED;
}

/* Reserve ownership before making a waiter runnable: no READY barging. */
static void grant_lock(int lock)
{
    int tid;
    if (locks[lock].owner != K_TID_NONE)
        return;
    tid = queue_pop(&locks[lock].waiters);
    if (tid != K_TID_NONE) {
        locks[lock].owner = tid;
        make_ready(tid);
    }
}

static void release_lock(int lock)
{
    locks[lock].owner = K_TID_NONE;
    grant_lock(lock);
}

void k_init(void)
{
    int i;
    current = K_TID_NONE;
    ready = (queue){0};
    for (i = 0; i < K_MAX_THREADS; ++i) {
        threads[i] = (thread_entry){0};
        threads[i].object = K_HANDLE_NONE;
        threads[i].lock = K_HANDLE_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        locks[i] = (lock_entry){0};
        locks[i].owner = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_CONDS; ++i)
        conds[i] = (cond_entry){0};
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int tid;
    if (fn == NULL)
        return K_TID_NONE;
    for (tid = 0; tid < K_MAX_THREADS; ++tid) {
        if (threads[tid].state == K_UNUSED ||
            threads[tid].state == K_EXITED) {
            threads[tid] = (thread_entry){0};
            threads[tid].fn = fn;
            threads[tid].arg = arg;
            threads[tid].object = K_HANDLE_NONE;
            threads[tid].lock = K_HANDLE_NONE;
            make_ready(tid);
            return tid;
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
    return current;
}

int k_run(int max_steps)
{
    int steps = 0;
    if (max_steps < 0)
        return -1;
    /* A callback cannot recursively advance another scheduling step. */
    if (current != K_TID_NONE)
        return 0;
    while (steps < max_steps && ready.count != 0) {
        int tid = queue_pop(&ready);
        if (threads[tid].state != K_READY)
            continue;
        current = tid;
        threads[tid].fn(threads[tid].arg);
        current = K_TID_NONE;
        ++steps;
        if (threads[tid].state == K_READY)
            queue_back(&ready, tid);
    }
    return steps;
}

void k_yield(void)
{
    if (in_step()) {
        queue_remove(&ready, current);
        queue_back(&ready, current);
    }
}

void k_exit(void)
{
    int tid;
    if (!in_step())
        return;
    queue_remove(&ready, current);
    threads[current].state = K_EXITED;
    threads[current].wait = WAIT_NONE;
    while ((tid = queue_pop(&threads[current].joiners)) != K_TID_NONE) {
        threads[tid].wait = JOIN_DONE;
        make_ready(tid);
    }
}

int k_join(int tid)
{
    thread_entry *t;
    if (!in_step() || tid < 0 || tid >= K_MAX_THREADS ||
        tid == current || threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    t = &threads[current];
    /* A completed join remains completed if the exited slot was reused. */
    if ((t->wait == JOIN_DONE && t->object == tid) ||
        threads[tid].state == K_EXITED) {
        t->wait = WAIT_NONE;
        t->object = K_TID_NONE;
        return 0;
    }
    t->wait = WAIT_JOIN;
    t->object = tid;
    queue_back(&threads[tid].joiners, current);
    block_current();
    return K_PENDING;
}

int k_lock_create(void)
{
    int lock;
    for (lock = 0; lock < K_MAX_LOCKS; ++lock) {
        if (!locks[lock].used) {
            locks[lock] = (lock_entry){0};
            locks[lock].used = 1;
            locks[lock].owner = K_TID_NONE;
            return lock;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    if (!in_step() || !valid_lock(lock))
        return -K_EINVAL;
    if (locks[lock].owner == current) {
        if (threads[current].wait == WAIT_LOCK &&
            threads[current].object == lock)
            threads[current].wait = WAIT_NONE;
        return 0;
    }
    if (locks[lock].owner == K_TID_NONE) {
        /* Normally an unowned lock has no waiters; honor them if present. */
        grant_lock(lock);
        if (locks[lock].owner == K_TID_NONE) {
            locks[lock].owner = current;
            return 0;
        }
    }
    threads[current].wait = WAIT_LOCK;
    threads[current].object = lock;
    queue_back(&locks[lock].waiters, current);
    block_current();
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!in_step() || !valid_lock(lock))
        return -K_EINVAL;
    if (locks[lock].owner != current)
        return -K_EPERM;
    release_lock(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!valid_lock(lock))
        return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].waiters.count)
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
    int cond;
    for (cond = 0; cond < K_MAX_CONDS; ++cond) {
        if (!conds[cond].used) {
            conds[cond] = (cond_entry){0};
            conds[cond].used = 1;
            return cond;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    thread_entry *t;
    if (!in_step() || !valid_cond(cond) || !valid_lock(lock))
        return -K_EINVAL;
    if (locks[lock].owner != current)
        return -K_EINVAL;
    t = &threads[current];
    if (t->wait == WAIT_RELOCK && t->object == cond && t->lock == lock) {
        t->wait = WAIT_NONE;
        t->object = K_HANDLE_NONE;
        t->lock = K_HANDLE_NONE;
        return 0;
    }
    t->wait = WAIT_COND;
    t->object = cond;
    t->lock = lock;
    queue_back(&conds[cond].waiters, current);
    block_current();
    release_lock(lock);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int tid, lock;
    if (!valid_cond(cond))
        return -K_EINVAL;
    tid = queue_pop(&conds[cond].waiters);
    if (tid == K_TID_NONE)
        return 0;
    lock = threads[tid].lock;
    threads[tid].wait = WAIT_RELOCK;
    queue_front(&locks[lock].waiters, tid);
    grant_lock(lock);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int i, tid, lock;
    queue waking;
    if (!valid_cond(cond))
        return -K_EINVAL;
    waking = conds[cond].waiters;
    conds[cond].waiters.count = 0;
    /* Build the complete FIFO prefix before granting any free lock. */
    for (i = waking.count; i > 0; --i) {
        tid = waking.tid[i - 1];
        lock = threads[tid].lock;
        threads[tid].wait = WAIT_RELOCK;
        queue_front(&locks[lock].waiters, tid);
    }
    /* Grant different free locks in original condition-wait order as well. */
    for (i = 0; i < waking.count; ++i)
        grant_lock(threads[waking.tid[i]].lock);
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!valid_cond(cond))
        return -K_EINVAL;
    if (conds[cond].waiters.count)
        return -K_EBUSY;
    conds[cond].used = 0;
    return 0;
}
