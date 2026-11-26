#include "kernel.h"

/* All queues contain thread ids, and can never exceed the thread table. */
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
    int object;
    int lock;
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

static int valid_tid(int tid)
{
    return tid >= 0 && tid < K_MAX_THREADS && threads[tid].state != K_UNUSED;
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
    return valid_tid(current) && threads[current].state == K_READY;
}

static void remove_id(queue *q, int id)
{
    int i;
    for (i = 0; i < q->count; ++i) {
        if (q->ids[i] == id) {
            int j;
            for (j = i + 1; j < q->count; ++j)
                q->ids[j - 1] = q->ids[j];
            --q->count;
            return;
        }
    }
}

static void append(queue *q, int id)
{
    int i;
    for (i = 0; i < q->count; ++i)
        if (q->ids[i] == id)
            return;
    if (q->count < K_MAX_THREADS)
        q->ids[q->count++] = id;
}

static void prepend(queue *q, int id)
{
    int i;
    remove_id(q, id);
    if (q->count >= K_MAX_THREADS)
        return;
    for (i = q->count; i > 0; --i)
        q->ids[i] = q->ids[i - 1];
    q->ids[0] = id;
    ++q->count;
}

static int pop(queue *q)
{
    int id;
    if (q->count == 0)
        return K_TID_NONE;
    id = q->ids[0];
    remove_id(q, id);
    return id;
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

static void clear_wait(int tid)
{
    threads[tid].wait_kind = WAIT_NONE;
    threads[tid].object = K_HANDLE_NONE;
    threads[tid].lock = K_HANDLE_NONE;
    threads[tid].completed = 0;
}

/* Transfer ownership before making the recipient runnable. */
static void handoff(int lock)
{
    int tid = pop(&locks[lock].waiters);
    locks[lock].owner = tid;
    if (tid != K_TID_NONE) {
        threads[tid].completed = 1;
        make_ready(tid);
    }
}

void k_init(void)
{
    int i;
    ready = (queue){ {0}, 0 };
    current = K_TID_NONE;
    running = 0;
    for (i = 0; i < K_MAX_THREADS; ++i) {
        threads[i] = (thread_entry){0};
        clear_wait(i);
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
    int i;
    if (fn == NULL)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; ++i) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i] = (thread_entry){0};
            threads[i].fn = fn;
            threads[i].arg = arg;
            clear_wait(i);
            make_ready(i);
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
        if (threads[tid].state != K_READY)
            continue;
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
    int i;
    int tid = current;
    if (!valid_tid(tid) || threads[tid].state == K_EXITED)
        return;
    remove_id(&ready, tid);
    for (i = 0; i < K_MAX_LOCKS; ++i)
        remove_id(&locks[i].waiters, tid);
    for (i = 0; i < K_MAX_CONDS; ++i)
        remove_id(&conds[i].waiters, tid);
    threads[tid].state = K_EXITED;
    clear_wait(tid);
    for (i = 0; i < K_MAX_LOCKS; ++i)
        if (locks[i].used && locks[i].owner == tid)
            handoff(i);
    for (i = 0; i < K_MAX_THREADS; ++i) {
        if (threads[i].state == K_BLOCKED &&
            threads[i].wait_kind == WAIT_JOIN && threads[i].object == tid) {
            threads[i].completed = 1;
            make_ready(i);
        }
    }
}

int k_join(int tid)
{
    thread_entry *t;
    if (!active() || !valid_tid(tid) || tid == current)
        return -K_EINVAL;
    t = &threads[current];
    if (t->wait_kind == WAIT_JOIN && t->object == tid && t->completed) {
        clear_wait(current);
        return 0;
    }
    if (threads[tid].state == K_EXITED)
        return 0;
    if (t->wait_kind != WAIT_NONE)
        return -K_EINVAL;
    t->wait_kind = WAIT_JOIN;
    t->object = tid;
    t->completed = 0;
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
    if (locks[lock].owner == current) {
        if (t->wait_kind == WAIT_LOCK && t->lock == lock)
            clear_wait(current);
        return 0;
    }
    if (t->wait_kind != WAIT_NONE)
        return -K_EINVAL;
    if (locks[lock].owner == K_TID_NONE) {
        locks[lock].owner = current;
        return 0;
    }
    t->wait_kind = WAIT_LOCK;
    t->lock = lock;
    t->object = lock;
    t->completed = 0;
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
    handoff(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    int i;
    if (!valid_lock(lock))
        return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].waiters.count != 0)
        return -K_EBUSY;
    for (i = 0; i < K_MAX_THREADS; ++i)
        if (threads[i].wait_kind == WAIT_COND && threads[i].lock == lock)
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
    if (t->wait_kind == WAIT_COND && t->object == cond &&
        t->lock == lock && t->completed && locks[lock].owner == current) {
        clear_wait(current);
        return 0;
    }
    if (locks[lock].owner != current || t->wait_kind != WAIT_NONE)
        return -K_EINVAL;
    t->wait_kind = WAIT_COND;
    t->object = cond;
    t->lock = lock;
    t->completed = 0;
    append(&conds[cond].waiters, current);
    block_current();
    handoff(lock);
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
    prepend(&locks[lock].waiters, tid);
    if (locks[lock].owner == K_TID_NONE)
        handoff(lock);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int ids[K_MAX_THREADS];
    int count = 0;
    int i;
    if (!valid_cond(cond))
        return -K_EINVAL;
    while (conds[cond].waiters.count != 0)
        ids[count++] = pop(&conds[cond].waiters);
    /* Reverse insertion preserves FIFO within the priority batch. */
    for (i = count; i > 0; --i) {
        int tid = ids[i - 1];
        prepend(&locks[threads[tid].lock].waiters, tid);
    }
    /* Grant free locks in the original condition FIFO order. */
    for (i = 0; i < count; ++i) {
        int lock = threads[ids[i]].lock;
        if (locks[lock].owner == K_TID_NONE)
            handoff(lock);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    int i;
    if (!valid_cond(cond))
        return -K_EINVAL;
    if (conds[cond].waiters.count != 0)
        return -K_EBUSY;
    for (i = 0; i < K_MAX_THREADS; ++i)
        if (threads[i].wait_kind == WAIT_COND && threads[i].object == cond)
            return -K_EBUSY;
    conds[cond].used = 0;
    return 0;
}
