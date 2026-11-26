#include "kernel.h"

/* All queues are bounded by the number of thread slots. */
typedef struct {
    int ids[K_MAX_THREADS];
    int count;
} queue;

enum { WAIT_NONE, WAIT_LOCK, WAIT_COND, WAIT_JOIN };
typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    int wait_kind;
    int wait_object;
    int wait_lock;
    int completed;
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

static void insert(queue *q, int position, int tid)
{
    int i;
    for (i = q->count; i > position; --i)
        q->ids[i] = q->ids[i - 1];
    q->ids[position] = tid;
    ++q->count;
}

static int remove_at(queue *q, int position)
{
    int tid = q->ids[position];
    int i;
    --q->count;
    for (i = position; i < q->count; ++i)
        q->ids[i] = q->ids[i + 1];
    return tid;
}

static int contains(const queue *q, int tid)
{
    int i;
    for (i = 0; i < q->count; ++i)
        if (q->ids[i] == tid)
            return 1;
    return 0;
}

static void make_ready(int tid)
{
    threads[tid].state = K_READY;
    if (!contains(&ready, tid))
        insert(&ready, ready.count, tid);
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
    return current >= 0 && current < K_MAX_THREADS &&
           threads[current].state == K_READY;
}

static void handoff(int lock)
{
    lock_entry *l = &locks[lock];
    l->owner = K_TID_NONE;
    if (l->waiters.count) {
        int tid = remove_at(&l->waiters, 0);
        l->owner = tid;
        threads[tid].completed = 1;
        make_ready(tid);
    }
}

static void clear_wait(thread_entry *t)
{
    t->wait_kind = WAIT_NONE;
    t->wait_object = K_HANDLE_NONE;
    t->wait_lock = K_HANDLE_NONE;
    t->completed = 0;
}

void k_init(void)
{
    int i;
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
    ready.count = 0;
    current = K_TID_NONE;
    running = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;
    if (!fn)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; ++i) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i] = (thread_entry){0};
            threads[i].fn = fn;
            threads[i].arg = arg;
            clear_wait(&threads[i]);
            make_ready(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    return tid >= 0 && tid < K_MAX_THREADS ? threads[tid].state : K_UNUSED;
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
    while (steps < max_steps && ready.count) {
        int tid = remove_at(&ready, 0);
        current = tid;
        threads[tid].fn(threads[tid].arg);
        ++steps;
        if (threads[tid].state == K_READY)
            make_ready(tid);
        current = K_TID_NONE;
    }
    running = 0;
    return steps;
}

void k_yield(void)
{
    if (active())
        make_ready(current);
}

void k_exit(void)
{
    int i;
    int tid = current;
    if (!active())
        return;
    threads[tid].state = K_EXITED;
    clear_wait(&threads[tid]);
    for (i = 0; i < ready.count; ++i) {
        if (ready.ids[i] == tid) {
            (void)remove_at(&ready, i);
            break;
        }
    }
    for (i = 0; i < K_MAX_LOCKS; ++i)
        if (locks[i].used && locks[i].owner == tid)
            handoff(i);
    for (i = 0; i < K_MAX_THREADS; ++i) {
        if (threads[i].state == K_BLOCKED &&
            threads[i].wait_kind == WAIT_JOIN &&
            threads[i].wait_object == tid) {
            threads[i].completed = 1;
            make_ready(i);
        }
    }
}

static void block_on(int kind, int object, int lock)
{
    thread_entry *t = &threads[current];
    int i;
    t->wait_kind = kind;
    t->wait_object = object;
    t->wait_lock = lock;
    t->completed = 0;
    t->state = K_BLOCKED;
    /* A yield earlier in this invocation may already have queued the caller. */
    for (i = 0; i < ready.count; ++i) {
        if (ready.ids[i] == current) {
            (void)remove_at(&ready, i);
            break;
        }
    }
}

int k_join(int tid)
{
    thread_entry *t;
    if (!active() || tid < 0 || tid >= K_MAX_THREADS ||
        threads[tid].state == K_UNUSED || tid == current)
        return -K_EINVAL;
    t = &threads[current];
    if ((t->wait_kind == WAIT_JOIN && t->wait_object == tid && t->completed) ||
        threads[tid].state == K_EXITED) {
        clear_wait(t);
        return 0;
    }
    block_on(WAIT_JOIN, tid, K_HANDLE_NONE);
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
    if (!valid_lock(lock) || !active())
        return -K_EINVAL;
    if (locks[lock].owner == K_TID_NONE || locks[lock].owner == current) {
        locks[lock].owner = current;
        if (threads[current].wait_kind == WAIT_LOCK &&
            threads[current].wait_object == lock)
            clear_wait(&threads[current]);
        return 0;
    }
    insert(&locks[lock].waiters, locks[lock].waiters.count, current);
    block_on(WAIT_LOCK, lock, lock);
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!valid_lock(lock))
        return -K_EINVAL;
    if (!active() || locks[lock].owner != current)
        return -K_EPERM;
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
    for (i = 0; i < K_MAX_THREADS; ++i)
        if (threads[i].state == K_BLOCKED &&
            threads[i].wait_kind == WAIT_COND && threads[i].wait_lock == lock)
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
    if (!valid_cond(cond) || !valid_lock(lock) || !active() ||
        locks[lock].owner != current)
        return -K_EINVAL;
    t = &threads[current];
    if (t->wait_kind == WAIT_COND && t->wait_object == cond &&
        t->wait_lock == lock && t->completed) {
        clear_wait(t);
        return 0;
    }
    insert(&conds[cond].waiters, conds[cond].waiters.count, current);
    block_on(WAIT_COND, cond, lock);
    handoff(lock);
    return K_PENDING;
}

/* Return whether the waiter was placed on the lock queue, rather than granted. */
static int signal_waiter(int cond, int position)
{
    int tid = remove_at(&conds[cond].waiters, 0);
    int lock = threads[tid].wait_lock;
    if (locks[lock].owner == K_TID_NONE) {
        locks[lock].owner = tid;
        threads[tid].completed = 1;
        make_ready(tid);
        return 0;
    }
    insert(&locks[lock].waiters, position, tid);
    return 1;
}

int k_cond_signal(int cond)
{
    if (!valid_cond(cond))
        return -K_EINVAL;
    if (conds[cond].waiters.count)
        (void)signal_waiter(cond, 0);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int positions[K_MAX_LOCKS] = {0};
    if (!valid_cond(cond))
        return -K_EINVAL;
    while (conds[cond].waiters.count) {
        int tid = conds[cond].waiters.ids[0];
        int lock = threads[tid].wait_lock;
        positions[lock] += signal_waiter(cond, positions[lock]);
    }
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
