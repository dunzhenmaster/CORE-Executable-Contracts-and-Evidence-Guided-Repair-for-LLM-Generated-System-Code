#include "kernel.h"

/* Every queue contains at most one entry for each thread. */
typedef struct {
    int ids[K_MAX_THREADS];
    int count;
} queue;

enum { W_NONE, W_LOCK, W_COND, W_JOIN };
enum { C_SLEEP, C_RELOCK, C_DONE };

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    unsigned long generation;
    int wait_kind;
    int wait_object;
    int wait_lock;
    int phase;
    queue joiners;
} thread;

typedef struct {
    int used;
    int owner;
    queue waiters;
} lock_object;

typedef struct {
    int used;
    queue waiters;
} cond_object;

static thread threads[K_MAX_THREADS];
static lock_object locks[K_MAX_LOCKS];
static cond_object conds[K_MAX_CONDS];
static queue ready;
static int current = K_TID_NONE;
static int running;
static unsigned long generation_source;
static unsigned long current_generation;

static void q_remove(queue *q, int tid)
{
    int i;
    for (i = 0; i < q->count; ++i) {
        if (q->ids[i] == tid) {
            int j;
            for (j = i + 1; j < q->count; ++j)
                q->ids[j - 1] = q->ids[j];
            --q->count;
            return;
        }
    }
}

static void q_insert(queue *q, int tid, int position)
{
    int i;
    for (i = 0; i < q->count; ++i)
        if (q->ids[i] == tid)
            return;
    if (q->count == K_MAX_THREADS)
        return;
    for (i = q->count; i > position; --i)
        q->ids[i] = q->ids[i - 1];
    q->ids[position] = tid;
    ++q->count;
}

static void q_push(queue *q, int tid)
{
    q_insert(q, tid, q->count);
}

static int q_pop(queue *q)
{
    int tid;
    if (q->count == 0)
        return K_TID_NONE;
    tid = q->ids[0];
    q_remove(q, tid);
    return tid;
}

static int valid_tid(int tid)
{
    return tid >= 0 && tid < K_MAX_THREADS &&
           threads[tid].state != K_UNUSED;
}

static int valid_lock(int handle)
{
    return handle >= 0 && handle < K_MAX_LOCKS && locks[handle].used;
}

static int valid_cond(int handle)
{
    return handle >= 0 && handle < K_MAX_CONDS && conds[handle].used;
}

static int active(void)
{
    return current >= 0 && current < K_MAX_THREADS &&
           threads[current].generation == current_generation &&
           threads[current].state == K_READY;
}

static void make_ready(int tid)
{
    threads[tid].state = K_READY;
    q_push(&ready, tid);
}

static void block_current(void)
{
    q_remove(&ready, current);
    threads[current].state = K_BLOCKED;
}

static void clear_wait(thread *t)
{
    t->wait_kind = W_NONE;
    t->wait_object = K_HANDLE_NONE;
    t->wait_lock = K_HANDLE_NONE;
    t->phase = 0;
}

/* Transfer ownership before enqueueing a woken thread. */
static void release_owner(int handle)
{
    int next = q_pop(&locks[handle].waiters);
    locks[handle].owner = next;
    if (next != K_TID_NONE) {
        if (threads[next].wait_kind == W_COND)
            threads[next].phase = C_DONE;
        make_ready(next);
    }
}

void k_init(void)
{
    int i;
    ready.count = 0;
    current = K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; ++i) {
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].state = K_UNUSED;
        threads[i].generation = ++generation_source;
        threads[i].joiners.count = 0;
        clear_wait(&threads[i]);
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
        if (threads[tid].state == K_UNUSED || threads[tid].state == K_EXITED) {
            thread *t = &threads[tid];
            t->fn = fn;
            t->arg = arg;
            t->generation = ++generation_source;
            t->joiners.count = 0;
            clear_wait(t);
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
    if (max_steps < 0)
        return -1;
    /* Nested scheduling would violate the single-step execution model. */
    if (running)
        return 0;
    running = 1;
    while (steps < max_steps && ready.count != 0) {
        int tid = q_pop(&ready);
        unsigned long generation = threads[tid].generation;
        current = tid;
        current_generation = generation;
        threads[tid].fn(threads[tid].arg);
        ++steps;
        if (threads[tid].generation == generation &&
            threads[tid].state == K_READY)
            q_push(&ready, tid);
        current = K_TID_NONE;
    }
    current = K_TID_NONE;
    running = 0;
    return steps;
}

void k_yield(void)
{
    if (active()) {
        q_remove(&ready, current);
        q_push(&ready, current);
    }
}

void k_exit(void)
{
    int i, tid;
    thread *t;
    if (!active())
        return;
    tid = current;
    t = &threads[tid];
    q_remove(&ready, tid);
    t->state = K_EXITED;
    clear_wait(t);
    /* An exited thread cannot retain resources indefinitely. */
    for (i = 0; i < K_MAX_LOCKS; ++i)
        if (locks[i].used && locks[i].owner == tid)
            release_owner(i);
    while (t->joiners.count != 0) {
        int waiter = q_pop(&t->joiners);
        threads[waiter].phase = 1;
        make_ready(waiter);
    }
}

int k_join(int tid)
{
    thread *t;
    if (!active() || tid == current || !valid_tid(tid))
        return -K_EINVAL;
    t = &threads[current];
    if ((t->wait_kind == W_JOIN && t->wait_object == tid && t->phase) ||
        threads[tid].state == K_EXITED) {
        clear_wait(t);
        return 0;
    }
    t->wait_kind = W_JOIN;
    t->wait_object = tid;
    t->phase = 0;
    q_push(&threads[tid].joiners, current);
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

int k_lock_acquire(int handle)
{
    thread *t;
    if (!valid_lock(handle) || !active())
        return -K_EINVAL;
    t = &threads[current];
    if (locks[handle].owner == K_TID_NONE || locks[handle].owner == current) {
        locks[handle].owner = current;
        if (t->wait_kind == W_LOCK && t->wait_object == handle)
            clear_wait(t);
        return 0;
    }
    t->wait_kind = W_LOCK;
    t->wait_object = handle;
    t->wait_lock = handle;
    q_push(&locks[handle].waiters, current);
    block_current();
    return K_PENDING;
}

int k_lock_release(int handle)
{
    if (!valid_lock(handle))
        return -K_EINVAL;
    if (!active() || locks[handle].owner != current)
        return -K_EPERM;
    release_owner(handle);
    return 0;
}

int k_lock_destroy(int handle)
{
    int i;
    if (!valid_lock(handle))
        return -K_EINVAL;
    if (locks[handle].owner != K_TID_NONE || locks[handle].waiters.count)
        return -K_EBUSY;
    /* A sleeping condition waiter still needs this lock on its return. */
    for (i = 0; i < K_MAX_THREADS; ++i)
        if (threads[i].wait_kind == W_COND && threads[i].wait_lock == handle)
            return -K_EBUSY;
    locks[handle].used = 0;
    return 0;
}

int k_lock_owner(int handle)
{
    return valid_lock(handle) ? locks[handle].owner : K_TID_NONE;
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

int k_cond_wait(int cond, int handle)
{
    thread *t;
    if (!valid_cond(cond) || !valid_lock(handle) || !active())
        return -K_EINVAL;
    t = &threads[current];
    if (t->wait_kind == W_COND && t->wait_object == cond &&
        t->wait_lock == handle && t->phase == C_DONE &&
        locks[handle].owner == current) {
        clear_wait(t);
        return 0;
    }
    if (locks[handle].owner != current)
        return -K_EINVAL;
    t->wait_kind = W_COND;
    t->wait_object = cond;
    t->wait_lock = handle;
    t->phase = C_SLEEP;
    q_push(&conds[cond].waiters, current);
    block_current();
    release_owner(handle);
    return K_PENDING;
}

/* A broadcast inserts a FIFO prefix, rather than reversing the waiters. */
static void transfer_waiter(int tid, int *prefix)
{
    thread *t = &threads[tid];
    int handle = t->wait_lock;
    t->phase = C_RELOCK;
    if (locks[handle].owner == K_TID_NONE) {
        locks[handle].owner = tid;
        t->phase = C_DONE;
        make_ready(tid);
    } else {
        q_insert(&locks[handle].waiters, tid, prefix[handle]);
        ++prefix[handle];
    }
}

int k_cond_signal(int cond)
{
    int prefix[K_MAX_LOCKS] = {0};
    int tid;
    if (!valid_cond(cond))
        return -K_EINVAL;
    tid = q_pop(&conds[cond].waiters);
    if (tid != K_TID_NONE)
        transfer_waiter(tid, prefix);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int prefix[K_MAX_LOCKS] = {0};
    if (!valid_cond(cond))
        return -K_EINVAL;
    while (conds[cond].waiters.count != 0)
        transfer_waiter(q_pop(&conds[cond].waiters), prefix);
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
        if (threads[i].wait_kind == W_COND && threads[i].wait_object == cond)
            return -K_EBUSY;
    conds[cond].used = 0;
    return 0;
}
