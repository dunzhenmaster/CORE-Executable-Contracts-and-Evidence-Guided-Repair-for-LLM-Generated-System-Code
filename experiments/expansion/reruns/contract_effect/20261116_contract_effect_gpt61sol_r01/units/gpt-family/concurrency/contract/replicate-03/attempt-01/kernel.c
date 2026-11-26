#include "kernel.h"

/* Every queue is bounded by the number of threads. */
typedef struct {
    int ids[K_MAX_THREADS];
    int count;
} Queue;

enum WaitKind { WAIT_NONE, WAIT_JOIN, WAIT_LOCK, WAIT_COND, WAIT_RELOCK,
                JOIN_DONE, COND_DONE };

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    enum WaitKind wait;
    int target;
    int cond;
    int lock;
    Queue joiners;
} Thread;

typedef struct {
    int used;
    int owner;
    Queue waiters;
} Lock;

typedef struct {
    int used;
    Queue waiters;
} Cond;

static Thread threads[K_MAX_THREADS];
static Lock locks[K_MAX_LOCKS];
static Cond conds[K_MAX_CONDS];
static Queue ready;
static int current = K_TID_NONE;

static int contains(const Queue *q, int tid)
{
    int i;
    for (i = 0; i < q->count; ++i)
        if (q->ids[i] == tid)
            return 1;
    return 0;
}

static void append(Queue *q, int tid)
{
    if (!contains(q, tid) && q->count < K_MAX_THREADS)
        q->ids[q->count++] = tid;
}

static void prepend(Queue *q, int tid)
{
    int i;
    if (contains(q, tid) || q->count == K_MAX_THREADS)
        return;
    for (i = q->count; i > 0; --i)
        q->ids[i] = q->ids[i - 1];
    q->ids[0] = tid;
    ++q->count;
}

static int pop(Queue *q)
{
    int tid, i;
    if (q->count == 0)
        return K_TID_NONE;
    tid = q->ids[0];
    --q->count;
    for (i = 0; i < q->count; ++i)
        q->ids[i] = q->ids[i + 1];
    return tid;
}

static void remove_id(Queue *q, int tid)
{
    int i, j;
    for (i = 0; i < q->count; ++i) {
        if (q->ids[i] == tid) {
            --q->count;
            for (j = i; j < q->count; ++j)
                q->ids[j] = q->ids[j + 1];
            return;
        }
    }
}

static int in_step(void)
{
    return current >= 0 && current < K_MAX_THREADS &&
           threads[current].state == K_READY;
}

static int valid_lock(int lock)
{
    return lock >= 0 && lock < K_MAX_LOCKS && locks[lock].used;
}

static int valid_cond(int cond)
{
    return cond >= 0 && cond < K_MAX_CONDS && conds[cond].used;
}

static void make_ready(int tid)
{
    threads[tid].state = K_READY;
    append(&ready, tid);
}

static void block_current(void)
{
    threads[current].state = K_BLOCKED;
    remove_id(&ready, current);
}

/* Called only after an owner has relinquished the lock, or on a free lock. */
static void grant_next(int lock)
{
    int tid;
    if (locks[lock].owner != K_TID_NONE)
        return;
    tid = pop(&locks[lock].waiters);
    if (tid == K_TID_NONE)
        return;
    locks[lock].owner = tid;
    if (threads[tid].wait == WAIT_RELOCK)
        threads[tid].wait = COND_DONE;
    else
        threads[tid].wait = WAIT_NONE;
    make_ready(tid);
}

void k_init(void)
{
    int i;
    for (i = 0; i < K_MAX_THREADS; ++i)
        threads[i] = (Thread){0};
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        locks[i] = (Lock){0};
        locks[i].owner = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_CONDS; ++i)
        conds[i] = (Cond){0};
    ready = (Queue){0};
    current = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int tid;
    if (fn == NULL)
        return K_TID_NONE;
    for (tid = 0; tid < K_MAX_THREADS; ++tid) {
        if (threads[tid].state == K_UNUSED || threads[tid].state == K_EXITED) {
            threads[tid] = (Thread){0};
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
    /* A scheduling invocation cannot interrupt the currently executing step. */
    if (current != K_TID_NONE)
        return 0;
    while (steps < max_steps && ready.count != 0) {
        int tid = pop(&ready);
        if (threads[tid].state != K_READY)
            continue;
        current = tid;
        threads[tid].fn(threads[tid].arg);
        current = K_TID_NONE;
        ++steps;
        if (threads[tid].state == K_READY)
            append(&ready, tid);
    }
    return steps;
}

void k_yield(void)
{
    if (in_step()) {
        remove_id(&ready, current);
        append(&ready, current);
    }
}

void k_exit(void)
{
    int tid;
    if (!in_step())
        return;
    remove_id(&ready, current);
    threads[current].state = K_EXITED;
    threads[current].wait = WAIT_NONE;
    while ((tid = pop(&threads[current].joiners)) != K_TID_NONE) {
        /* Remember completion even if the exited slot is reused before retry. */
        threads[tid].wait = JOIN_DONE;
        make_ready(tid);
    }
}

int k_join(int tid)
{
    Thread *self;
    if (!in_step() || tid < 0 || tid >= K_MAX_THREADS || tid == current)
        return -K_EINVAL;
    self = &threads[current];
    if (self->wait == JOIN_DONE && self->target == tid) {
        self->wait = WAIT_NONE;
        return 0;
    }
    if (threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (threads[tid].state == K_EXITED)
        return 0;
    self->wait = WAIT_JOIN;
    self->target = tid;
    append(&threads[tid].joiners, current);
    block_current();
    return K_PENDING;
}

int k_lock_create(void)
{
    int lock;
    for (lock = 0; lock < K_MAX_LOCKS; ++lock) {
        if (!locks[lock].used) {
            locks[lock] = (Lock){0};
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
    if (locks[lock].owner == current)
        return 0;
    if (locks[lock].owner == K_TID_NONE && locks[lock].waiters.count == 0) {
        locks[lock].owner = current;
        return 0;
    }
    threads[current].wait = WAIT_LOCK;
    threads[current].lock = lock;
    append(&locks[lock].waiters, current);
    block_current();
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!in_step() || !valid_lock(lock))
        return -K_EINVAL;
    if (locks[lock].owner != current)
        return -K_EPERM;
    locks[lock].owner = K_TID_NONE;
    grant_next(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!valid_lock(lock))
        return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].waiters.count != 0)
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
            conds[cond] = (Cond){0};
            conds[cond].used = 1;
            return cond;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    Thread *self;
    if (!in_step() || !valid_cond(cond) || !valid_lock(lock))
        return -K_EINVAL;
    self = &threads[current];
    if (self->wait == COND_DONE && self->cond == cond && self->lock == lock &&
        locks[lock].owner == current) {
        self->wait = WAIT_NONE;
        return 0;
    }
    if (locks[lock].owner != current)
        return -K_EINVAL;
    self->wait = WAIT_COND;
    self->cond = cond;
    self->lock = lock;
    append(&conds[cond].waiters, current);
    block_current();
    locks[lock].owner = K_TID_NONE;
    grant_next(lock);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int tid, lock;
    if (!valid_cond(cond))
        return -K_EINVAL;
    tid = pop(&conds[cond].waiters);
    if (tid == K_TID_NONE)
        return 0;
    lock = threads[tid].lock;
    threads[tid].wait = WAIT_RELOCK;
    prepend(&locks[lock].waiters, tid);
    grant_next(lock);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int moved[K_MAX_THREADS];
    int count = 0, i, tid;
    if (!valid_cond(cond))
        return -K_EINVAL;
    while ((tid = pop(&conds[cond].waiters)) != K_TID_NONE) {
        moved[count++] = tid;
        threads[tid].wait = WAIT_RELOCK;
    }
    /* Prepend the whole batch before handing out any free lock. Reverse
       insertion preserves each lock's FIFO order within this broadcast. */
    for (i = count; i > 0; --i) {
        tid = moved[i - 1];
        prepend(&locks[threads[tid].lock].waiters, tid);
    }
    /* Wake free-lock owners in the original condition FIFO order as well. */
    for (i = 0; i < count; ++i)
        grant_next(threads[moved[i]].lock);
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
