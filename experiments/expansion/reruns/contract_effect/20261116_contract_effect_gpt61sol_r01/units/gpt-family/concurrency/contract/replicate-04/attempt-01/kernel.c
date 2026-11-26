#include "kernel.h"

/* Each queue contains at most one entry per thread. */
typedef struct {
    int tid[K_MAX_THREADS];
    int count;
} queue;

enum { WAIT_NONE, WAIT_LOCK, WAIT_COND, WAIT_JOIN };

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    int waiting;
    int object;
    int lock;
    int completed;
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

static void remove_tid(queue *q, int tid)
{
    int i;
    for (i = 0; i < q->count; ++i) {
        if (q->tid[i] == tid) {
            int j;
            for (j = i + 1; j < q->count; ++j)
                q->tid[j - 1] = q->tid[j];
            --q->count;
            return;
        }
    }
}

static void append(queue *q, int tid)
{
    int i;
    for (i = 0; i < q->count; ++i)
        if (q->tid[i] == tid)
            return;
    if (q->count < K_MAX_THREADS)
        q->tid[q->count++] = tid;
}

static int pop(queue *q)
{
    int tid;
    if (q->count == 0)
        return K_TID_NONE;
    tid = q->tid[0];
    remove_tid(q, tid);
    return tid;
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
    remove_tid(&ready, current);
    threads[current].state = K_BLOCKED;
}

/* Ownership is reserved before the recipient is made runnable. */
static void grant_lock(int lock)
{
    int tid;
    if (locks[lock].owner != K_TID_NONE)
        return;
    tid = pop(&locks[lock].waiters);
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
    ready = (queue){ {0}, 0 };
    current = K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; ++i)
        threads[i] = (thread_entry){0};
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        locks[i] = (lock_entry){0};
        locks[i].owner = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_CONDS; ++i)
        conds[i] = (cond_entry){0};
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;
    if (fn == NULL)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; ++i) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i] = (thread_entry){0};
            threads[i].fn = fn;
            threads[i].arg = arg;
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
    return current;
}

int k_run(int max_steps)
{
    int steps = 0;
    if (max_steps < 0)
        return -1;
    /* A step cannot recursively invoke another step. */
    if (current != K_TID_NONE)
        return 0;
    while (steps < max_steps && ready.count != 0) {
        int tid = pop(&ready);
        if (threads[tid].state != K_READY)
            continue;
        current = tid;
        threads[tid].fn(threads[tid].arg);
        ++steps;
        if (threads[tid].state == K_READY)
            append(&ready, tid);
        current = K_TID_NONE;
    }
    return steps;
}

void k_yield(void)
{
    if (!in_step())
        return;
    remove_tid(&ready, current);
    append(&ready, current);
}

void k_exit(void)
{
    int tid;
    if (!in_step())
        return;
    remove_tid(&ready, current);
    threads[current].state = K_EXITED;
    while ((tid = pop(&threads[current].joiners)) != K_TID_NONE) {
        threads[tid].completed = 1;
        make_ready(tid);
    }
}

int k_join(int tid)
{
    thread_entry *self;
    if (!in_step() || tid < 0 || tid >= K_MAX_THREADS ||
        tid == current || threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    self = &threads[current];
    if ((self->waiting == WAIT_JOIN && self->object == tid &&
         self->completed) || threads[tid].state == K_EXITED) {
        self->waiting = WAIT_NONE;
        self->completed = 0;
        return 0;
    }
    self->waiting = WAIT_JOIN;
    self->object = tid;
    self->completed = 0;
    append(&threads[tid].joiners, current);
    block_current();
    return K_PENDING;
}

int k_lock_create(void)
{
    int i;
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        if (!locks[i].used) {
            locks[i] = (lock_entry){0};
            locks[i].used = 1;
            locks[i].owner = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    if (!valid_lock(lock) || !in_step())
        return -K_EINVAL;
    if (locks[lock].owner == K_TID_NONE)
        grant_lock(lock);
    if (locks[lock].owner == K_TID_NONE || locks[lock].owner == current) {
        locks[lock].owner = current;
        if (threads[current].waiting == WAIT_LOCK)
            threads[current].waiting = WAIT_NONE;
        return 0;
    }
    threads[current].waiting = WAIT_LOCK;
    threads[current].object = lock;
    append(&locks[lock].waiters, current);
    block_current();
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!valid_lock(lock) || !in_step())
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
            conds[i] = (cond_entry){0};
            conds[i].used = 1;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    thread_entry *self;
    if (!valid_cond(cond) || !valid_lock(lock) || !in_step())
        return -K_EINVAL;
    self = &threads[current];
    if (self->waiting == WAIT_COND && self->object == cond &&
        self->lock == lock) {
        if (self->completed && locks[lock].owner == current) {
            self->waiting = WAIT_NONE;
            self->completed = 0;
            return 0;
        }
        block_current();
        return K_PENDING;
    }
    if (locks[lock].owner != current)
        return -K_EINVAL;
    self->waiting = WAIT_COND;
    self->object = cond;
    self->lock = lock;
    self->completed = 0;
    append(&conds[cond].waiters, current);
    block_current();
    release_lock(lock);
    return K_PENDING;
}

/* Prepend a complete FIFO batch before granting any free lock. This preserves
 * both the condition FIFO order and its priority over existing lock waiters. */
static void wake_condition(int cond, int all)
{
    queue batch[K_MAX_LOCKS] = {0};
    queue awakened = { {0}, 0 };
    int tid;
    int lock;
    int i;
    do {
        tid = pop(&conds[cond].waiters);
        if (tid == K_TID_NONE)
            break;
        lock = threads[tid].lock;
        threads[tid].completed = 1;
        append(&batch[lock], tid);
        append(&awakened, tid);
    } while (all);

    for (lock = 0; lock < K_MAX_LOCKS; ++lock) {
        int i;
        if (batch[lock].count == 0)
            continue;
        for (i = 0; i < locks[lock].waiters.count; ++i)
            append(&batch[lock], locks[lock].waiters.tid[i]);
        locks[lock].waiters = batch[lock];
    }
    /* Make free-lock recipients READY in condition FIFO order, including when
     * different waiters use different locks. */
    for (i = 0; i < awakened.count; ++i)
        grant_lock(threads[awakened.tid[i]].lock);
}

int k_cond_signal(int cond)
{
    if (!valid_cond(cond))
        return -K_EINVAL;
    wake_condition(cond, 0);
    return 0;
}

int k_cond_broadcast(int cond)
{
    if (!valid_cond(cond))
        return -K_EINVAL;
    wake_condition(cond, 1);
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
