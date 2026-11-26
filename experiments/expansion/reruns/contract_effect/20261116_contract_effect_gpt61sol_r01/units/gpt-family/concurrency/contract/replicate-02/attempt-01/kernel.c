#include "kernel.h"

/* All queues contain at most one entry per thread. */
typedef struct {
    int tid[K_MAX_THREADS];
    int count;
} queue;

enum wait_kind { WAIT_NONE, WAIT_LOCK, WAIT_COND, WAIT_JOIN };

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    enum wait_kind wait;
    int object;
    int lock;
    int completed;
    queue joiners;
} thread_record;

typedef struct {
    int used;
    int owner;
    queue waiters;
} lock_record;

typedef struct {
    int used;
    queue waiters;
} cond_record;

static thread_record threads[K_MAX_THREADS];
static lock_record locks[K_MAX_LOCKS];
static cond_record conds[K_MAX_CONDS];
static queue ready;
static int current = K_TID_NONE;
static int running;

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
    queue_remove(q, tid);
    if (q->count == K_MAX_THREADS)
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
    return current >= 0 && current < K_MAX_THREADS;
}

static void make_ready(int tid)
{
    threads[tid].state = K_READY;
    queue_back(&ready, tid);
}

static void block_current(void)
{
    threads[current].state = K_BLOCKED;
    queue_remove(&ready, current);
}

/* Ownership is installed before the recipient can be scheduled. */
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
    for (i = 0; i < K_MAX_THREADS; ++i)
        threads[i] = (thread_record){0};
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        locks[i] = (lock_record){0};
        locks[i].owner = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_CONDS; ++i)
        conds[i] = (cond_record){0};
    ready = (queue){0};
    current = K_TID_NONE;
    running = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int tid;
    if (fn == NULL)
        return K_TID_NONE;
    for (tid = 0; tid < K_MAX_THREADS; ++tid) {
        if (threads[tid].state == K_UNUSED ||
            threads[tid].state == K_EXITED) {
            threads[tid] = (thread_record){0};
            threads[tid].fn = fn;
            threads[tid].arg = arg;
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
    /* A nested dispatcher cannot start another step inside the current step. */
    if (running)
        return 0;
    running = 1;
    while (steps < max_steps && ready.count != 0) {
        int tid = queue_pop(&ready);
        if (threads[tid].state != K_READY)
            continue;
        current = tid;
        threads[tid].fn(threads[tid].arg);
        current = K_TID_NONE;
        if (threads[tid].state == K_READY)
            queue_back(&ready, tid);
        ++steps;
    }
    running = 0;
    return steps;
}

void k_yield(void)
{
    if (in_step() && threads[current].state == K_READY) {
        queue_remove(&ready, current);
        queue_back(&ready, current);
    }
}

void k_exit(void)
{
    int tid;
    if (!in_step() || threads[current].state == K_EXITED)
        return;
    threads[current].state = K_EXITED;
    queue_remove(&ready, current);
    while ((tid = queue_pop(&threads[current].joiners)) != K_TID_NONE) {
        threads[tid].completed = 1;
        make_ready(tid);
    }
}

int k_join(int tid)
{
    thread_record *self;
    if (!in_step() || tid < 0 || tid >= K_MAX_THREADS ||
        tid == current || threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    self = &threads[current];
    /* Remember completion even when the exited target's slot is reused. */
    if ((self->wait == WAIT_JOIN && self->object == tid && self->completed) ||
        threads[tid].state == K_EXITED) {
        self->wait = WAIT_NONE;
        self->completed = 0;
        return 0;
    }
    self->wait = WAIT_JOIN;
    self->object = tid;
    self->completed = 0;
    queue_back(&threads[tid].joiners, current);
    block_current();
    return K_PENDING;
}

int k_lock_create(void)
{
    int lock;
    for (lock = 0; lock < K_MAX_LOCKS; ++lock) {
        if (!locks[lock].used) {
            locks[lock] = (lock_record){0};
            locks[lock].used = 1;
            locks[lock].owner = K_TID_NONE;
            return lock;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    thread_record *self;
    if (!in_step() || !valid_lock(lock))
        return -K_EINVAL;
    self = &threads[current];
    if (locks[lock].owner == K_TID_NONE)
        grant_lock(lock);
    if (locks[lock].owner == K_TID_NONE)
        locks[lock].owner = current;
    if (locks[lock].owner == current) {
        if (self->wait == WAIT_LOCK && self->object == lock)
            self->wait = WAIT_NONE;
        return 0;
    }
    self->wait = WAIT_LOCK;
    self->object = lock;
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
    if (locks[lock].owner != K_TID_NONE || locks[lock].waiters.count != 0)
        return -K_EBUSY;
    locks[lock] = (lock_record){0};
    locks[lock].owner = K_TID_NONE;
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
            conds[cond] = (cond_record){0};
            conds[cond].used = 1;
            return cond;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    thread_record *self;
    if (!in_step() || !valid_cond(cond) || !valid_lock(lock))
        return -K_EINVAL;
    self = &threads[current];
    if (locks[lock].owner != current)
        return -K_EINVAL;
    if (self->wait == WAIT_COND && self->object == cond &&
        self->lock == lock && self->completed) {
        self->wait = WAIT_NONE;
        self->completed = 0;
        return 0;
    }
    self->wait = WAIT_COND;
    self->object = cond;
    self->lock = lock;
    self->completed = 0;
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
    threads[tid].completed = 1;
    queue_front(&locks[lock].waiters, tid);
    grant_lock(lock);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int tids[K_MAX_THREADS];
    int count = 0;
    int i, tid;
    if (!valid_cond(cond))
        return -K_EINVAL;
    while ((tid = queue_pop(&conds[cond].waiters)) != K_TID_NONE)
        tids[count++] = tid;
    /* Prepend the whole batch before granting any free lock. Reversing the
       insertion order preserves FIFO within each lock's priority prefix. */
    for (i = count; i > 0; --i) {
        tid = tids[i - 1];
        threads[tid].completed = 1;
        queue_front(&locks[threads[tid].lock].waiters, tid);
    }
    /* Distinct free locks wake recipients in original condition FIFO order. */
    for (i = 0; i < count; ++i)
        grant_lock(threads[tids[i]].lock);
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!valid_cond(cond))
        return -K_EINVAL;
    if (conds[cond].waiters.count != 0)
        return -K_EBUSY;
    conds[cond] = (cond_record){0};
    return 0;
}
