#include "kernel.h"

/* All queues contain each thread at most once. */
typedef struct {
    int ids[K_MAX_THREADS];
    int count;
} queue;

enum wait_kind { WAIT_NONE, WAIT_LOCK, WAIT_COND, WAIT_JOIN };

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    enum wait_kind waiting;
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
static int running;

static int contains(const queue *q, int tid)
{
    int i;
    for (i = 0; i < q->count; ++i)
        if (q->ids[i] == tid)
            return 1;
    return 0;
}

static void append(queue *q, int tid)
{
    if (!contains(q, tid) && q->count < K_MAX_THREADS)
        q->ids[q->count++] = tid;
}

static void prepend(queue *q, int tid)
{
    int i;
    if (contains(q, tid) || q->count == K_MAX_THREADS)
        return;
    for (i = q->count; i > 0; --i)
        q->ids[i] = q->ids[i - 1];
    q->ids[0] = tid;
    ++q->count;
}

static void remove_id(queue *q, int tid)
{
    int i, j;
    for (i = 0; i < q->count; ++i) {
        if (q->ids[i] == tid) {
            for (j = i + 1; j < q->count; ++j)
                q->ids[j - 1] = q->ids[j];
            --q->count;
            return;
        }
    }
}

static int pop(queue *q)
{
    int tid = q->ids[0];
    remove_id(q, tid);
    return tid;
}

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

static int active(void)
{
    return current >= 0 && threads[current].state == K_READY;
}

static void wake(int tid)
{
    threads[tid].state = K_READY;
    append(&ready, tid);
}

static void block_current(void)
{
    threads[current].state = K_BLOCKED;
    remove_id(&ready, current);
}

static void handoff(int lock)
{
    lock_entry *l = &locks[lock];
    if (l->owner == K_TID_NONE && l->waiters.count != 0) {
        int tid = pop(&l->waiters);
        l->owner = tid;
        threads[tid].completed = 1;
        wake(tid);
    }
}

static void clear_wait(thread_entry *t)
{
    t->waiting = WAIT_NONE;
    t->object = K_HANDLE_NONE;
    t->lock = K_HANDLE_NONE;
    t->completed = 0;
}

void k_init(void)
{
    int i;
    ready = (queue){ {0}, 0 };
    for (i = 0; i < K_MAX_THREADS; ++i) {
        threads[i] = (thread_entry){0};
        clear_wait(&threads[i]);
    }
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        locks[i] = (lock_entry){0};
        locks[i].owner = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_CONDS; ++i)
        conds[i] = (cond_entry){0};
    current = K_TID_NONE;
    running = 0;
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
            clear_wait(&threads[i]);
            wake(i);
            return i;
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
    if (max_steps < 0)
        return -1;
    if (running)
        return 0;
    running = 1;
    while (steps < max_steps && ready.count != 0) {
        int tid = pop(&ready);
        current = tid;
        threads[tid].fn(threads[tid].arg);
        ++steps;
        if (threads[tid].state == K_READY)
            append(&ready, tid);
        current = K_TID_NONE;
    }
    running = 0;
    return steps;
}

void k_yield(void)
{
    if (active()) {
        remove_id(&ready, current);
        append(&ready, current);
    }
}

void k_exit(void)
{
    int i, tid;
    thread_entry *t;
    if (current == K_TID_NONE || threads[current].state == K_EXITED)
        return;
    tid = current;
    t = &threads[tid];
    remove_id(&ready, tid);
    for (i = 0; i < K_MAX_LOCKS; ++i)
        remove_id(&locks[i].waiters, tid);
    for (i = 0; i < K_MAX_CONDS; ++i)
        remove_id(&conds[i].waiters, tid);
    for (i = 0; i < K_MAX_THREADS; ++i)
        remove_id(&threads[i].joiners, tid);
    clear_wait(t);
    t->state = K_EXITED;
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        if (locks[i].used && locks[i].owner == tid) {
            locks[i].owner = K_TID_NONE;
            handoff(i);
        }
    }
    while (t->joiners.count != 0) {
        int waiter = pop(&t->joiners);
        threads[waiter].completed = 1;
        wake(waiter);
    }
}

int k_join(int tid)
{
    thread_entry *t;
    if (!valid_tid(tid) || tid == current)
        return -K_EINVAL;
    if (active()) {
        t = &threads[current];
        if (t->waiting == WAIT_JOIN && t->object == tid && t->completed) {
            clear_wait(t);
            return 0;
        }
    }
    if (threads[tid].state == K_EXITED)
        return 0;
    if (!active())
        return -K_EINVAL;
    t = &threads[current];
    if (t->waiting != WAIT_NONE)
        return -K_EINVAL;
    t->waiting = WAIT_JOIN;
    t->object = tid;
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
    thread_entry *t;
    if (!valid_lock(lock) || !active())
        return -K_EINVAL;
    t = &threads[current];
    if (t->waiting == WAIT_LOCK && t->object == lock &&
        t->completed && locks[lock].owner == current) {
        clear_wait(t);
        return 0;
    }
    if (t->waiting != WAIT_NONE)
        return -K_EINVAL;
    if (locks[lock].owner == current)
        return 0;
    if (locks[lock].owner == K_TID_NONE) {
        locks[lock].owner = current;
        return 0;
    }
    t->waiting = WAIT_LOCK;
    t->object = lock;
    t->lock = lock;
    append(&locks[lock].waiters, current);
    block_current();
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!valid_lock(lock))
        return -K_EINVAL;
    if (!active() || locks[lock].owner != current)
        return -K_EPERM;
    locks[lock].owner = K_TID_NONE;
    handoff(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    int i;
    if (!valid_lock(lock))
        return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].waiters.count)
        return -K_EBUSY;
    /* A sleeping condition waiter still needs this lock to return. */
    for (i = 0; i < K_MAX_THREADS; ++i)
        if (threads[i].waiting == WAIT_COND && threads[i].lock == lock)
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
    thread_entry *t;
    if (!valid_cond(cond) || !valid_lock(lock) || !active())
        return -K_EINVAL;
    t = &threads[current];
    if (t->waiting == WAIT_COND && t->object == cond && t->lock == lock &&
        t->completed && locks[lock].owner == current) {
        clear_wait(t);
        return 0;
    }
    if (t->waiting != WAIT_NONE || locks[lock].owner != current)
        return -K_EINVAL;
    t->waiting = WAIT_COND;
    t->object = cond;
    t->lock = lock;
    append(&conds[cond].waiters, current);
    block_current();
    locks[lock].owner = K_TID_NONE;
    handoff(lock);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int tid, lock;
    if (!valid_cond(cond))
        return -K_EINVAL;
    if (!conds[cond].waiters.count)
        return 0;
    tid = pop(&conds[cond].waiters);
    lock = threads[tid].lock;
    prepend(&locks[lock].waiters, tid);
    handoff(lock);
    return 0;
}

int k_cond_broadcast(int cond)
{
    queue batch;
    int i;
    if (!valid_cond(cond))
        return -K_EINVAL;
    batch = conds[cond].waiters;
    conds[cond].waiters.count = 0;
    /* Prepend the entire batch, preserving FIFO within each lock queue. */
    for (i = batch.count; i > 0; --i) {
        int tid = batch.ids[i - 1];
        prepend(&locks[threads[tid].lock].waiters, tid);
    }
    for (i = 0; i < batch.count; ++i)
        handoff(threads[batch.ids[i]].lock);
    return 0;
}

int k_cond_destroy(int cond)
{
    int i;
    if (!valid_cond(cond))
        return -K_EINVAL;
    if (conds[cond].waiters.count)
        return -K_EBUSY;
    for (i = 0; i < K_MAX_THREADS; ++i)
        if (threads[i].waiting == WAIT_COND && threads[i].object == cond)
            return -K_EBUSY;
    conds[cond].used = 0;
    return 0;
}
