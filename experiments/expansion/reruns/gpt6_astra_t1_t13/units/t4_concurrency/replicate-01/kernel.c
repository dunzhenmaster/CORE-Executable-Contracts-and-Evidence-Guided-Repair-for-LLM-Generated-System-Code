#include "kernel.h"

#include <string.h>

/* Each queue contains at most one entry per thread. */
typedef struct {
    int ids[K_MAX_THREADS];
    int count;
} tid_queue;

enum wait_kind { WAIT_NONE, WAIT_LOCK, WAIT_COND, WAIT_JOIN };

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    unsigned long generation;
    enum wait_kind wait_kind;
    int wait_object;
    int wait_lock;
    int completed;
} thread_entry;

typedef struct {
    int used;
    int owner;
    tid_queue waiters;
} lock_entry;

typedef struct {
    int used;
    tid_queue waiters;
} cond_entry;

static thread_entry threads[K_MAX_THREADS];
static lock_entry locks[K_MAX_LOCKS];
static cond_entry conds[K_MAX_CONDS];
static tid_queue ready;
static int current = K_TID_NONE;
static unsigned long current_generation;
static int running;

static int queue_contains(const tid_queue *q, int tid)
{
    int i;
    for (i = 0; i < q->count; ++i)
        if (q->ids[i] == tid)
            return 1;
    return 0;
}

static void queue_append(tid_queue *q, int tid)
{
    if (!queue_contains(q, tid) && q->count < K_MAX_THREADS)
        q->ids[q->count++] = tid;
}

static void queue_prepend(tid_queue *q, int tid)
{
    int i;
    if (queue_contains(q, tid) || q->count == K_MAX_THREADS)
        return;
    for (i = q->count; i > 0; --i)
        q->ids[i] = q->ids[i - 1];
    q->ids[0] = tid;
    ++q->count;
}

static void queue_remove(tid_queue *q, int tid)
{
    int i, out = 0;
    for (i = 0; i < q->count; ++i)
        if (q->ids[i] != tid)
            q->ids[out++] = q->ids[i];
    q->count = out;
}

static int queue_pop(tid_queue *q)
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

static int live_caller(void)
{
    return current >= 0 && current < K_MAX_THREADS &&
           threads[current].generation == current_generation &&
           threads[current].state != K_UNUSED &&
           threads[current].state != K_EXITED;
}

static int ready_caller(void)
{
    return live_caller() && threads[current].state == K_READY;
}

static void clear_wait(thread_entry *thread)
{
    thread->wait_kind = WAIT_NONE;
    thread->wait_object = K_HANDLE_NONE;
    thread->wait_lock = K_HANDLE_NONE;
    thread->completed = 0;
}

static void make_ready(int tid)
{
    threads[tid].state = K_READY;
    queue_append(&ready, tid);
}

static void block_caller(void)
{
    queue_remove(&ready, current);
    threads[current].state = K_BLOCKED;
}

/* Ownership is assigned before enqueueing the resumed thread as READY. */
static void hand_off_lock(int lock)
{
    int tid;
    locks[lock].owner = K_TID_NONE;
    while ((tid = queue_pop(&locks[lock].waiters)) != K_TID_NONE) {
        thread_entry *thread = &threads[tid];
        if (thread->state != K_BLOCKED)
            continue;
        if (!((thread->wait_kind == WAIT_LOCK &&
               thread->wait_object == lock) ||
              (thread->wait_kind == WAIT_COND &&
               thread->wait_lock == lock)))
            continue;
        locks[lock].owner = tid;
        thread->completed = 1;
        make_ready(tid);
        break;
    }
}

void k_init(void)
{
    int i;
    memset(threads, 0, sizeof threads);
    memset(locks, 0, sizeof locks);
    memset(conds, 0, sizeof conds);
    memset(&ready, 0, sizeof ready);
    for (i = 0; i < K_MAX_THREADS; ++i)
        clear_wait(&threads[i]);
    for (i = 0; i < K_MAX_LOCKS; ++i)
        locks[i].owner = K_TID_NONE;
    current = K_TID_NONE;
    current_generation = 0;
    running = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int tid;
    if (fn == NULL)
        return K_TID_NONE;
    for (tid = 0; tid < K_MAX_THREADS; ++tid) {
        thread_entry *thread = &threads[tid];
        if (thread->state == K_UNUSED || thread->state == K_EXITED) {
            ++thread->generation;
            thread->fn = fn;
            thread->arg = arg;
            clear_wait(thread);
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
    int executed = 0;
    if (max_steps < 0)
        return -1;
    /* A callback cannot recursively consume another callback's turn. */
    if (running)
        return 0;
    running = 1;
    while (executed < max_steps && ready.count != 0) {
        int tid = queue_pop(&ready);
        unsigned long generation;
        k_thread_fn fn;
        void *arg;
        if (threads[tid].state != K_READY)
            continue;
        current = tid;
        generation = threads[tid].generation;
        current_generation = generation;
        fn = threads[tid].fn;
        arg = threads[tid].arg;
        ++executed;
        fn(arg);
        /* The callback may have exited and reused its own slot. */
        if (threads[tid].generation == generation &&
            threads[tid].state == K_READY)
            queue_append(&ready, tid);
        current = K_TID_NONE;
        current_generation = 0;
    }
    running = 0;
    return executed;
}

void k_yield(void)
{
    if (ready_caller())
        queue_append(&ready, current);
}

void k_exit(void)
{
    int tid, i;
    if (!live_caller())
        return;
    tid = current;
    threads[tid].state = K_EXITED;
    queue_remove(&ready, tid);
    for (i = 0; i < K_MAX_LOCKS; ++i)
        queue_remove(&locks[i].waiters, tid);
    for (i = 0; i < K_MAX_CONDS; ++i)
        queue_remove(&conds[i].waiters, tid);
    clear_wait(&threads[tid]);
    /* An exited slot must not remain an owner when it is reused. */
    for (i = 0; i < K_MAX_LOCKS; ++i)
        if (locks[i].used && locks[i].owner == tid)
            hand_off_lock(i);
    for (i = 0; i < K_MAX_THREADS; ++i) {
        thread_entry *waiter = &threads[i];
        if (waiter->state == K_BLOCKED &&
            waiter->wait_kind == WAIT_JOIN &&
            waiter->wait_object == tid) {
            waiter->completed = 1;
            make_ready(i);
        }
    }
}

int k_join(int tid)
{
    thread_entry *thread;
    if (!valid_tid(tid) || tid == current)
        return -K_EINVAL;
    if (!ready_caller())
        return threads[tid].state == K_EXITED ? 0 : -K_EINVAL;
    thread = &threads[current];
    if (thread->wait_kind == WAIT_JOIN && thread->wait_object == tid) {
        /* Remember completion even if the target's slot was respawned. */
        if (thread->completed || threads[tid].state == K_EXITED) {
            clear_wait(thread);
            return 0;
        }
        block_caller();
        return K_PENDING;
    }
    if (threads[tid].state == K_EXITED)
        return 0;
    if (thread->wait_kind != WAIT_NONE)
        return -K_EINVAL;
    thread->wait_kind = WAIT_JOIN;
    thread->wait_object = tid;
    thread->completed = 0;
    block_caller();
    return K_PENDING;
}

int k_lock_create(void)
{
    int lock;
    for (lock = 0; lock < K_MAX_LOCKS; ++lock) {
        if (!locks[lock].used) {
            locks[lock].used = 1;
            locks[lock].owner = K_TID_NONE;
            locks[lock].waiters.count = 0;
            return lock;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    thread_entry *thread;
    if (!valid_lock(lock) || !ready_caller())
        return -K_EINVAL;
    thread = &threads[current];
    if (locks[lock].owner == current) {
        if (thread->wait_kind == WAIT_LOCK && thread->wait_object == lock)
            clear_wait(thread);
        return 0;
    }
    if (thread->wait_kind != WAIT_NONE) {
        if (thread->wait_kind == WAIT_LOCK &&
            thread->wait_object == lock && !thread->completed) {
            block_caller();
            return K_PENDING;
        }
        return -K_EINVAL;
    }
    if (locks[lock].owner == K_TID_NONE) {
        locks[lock].owner = current;
        return 0;
    }
    thread->wait_kind = WAIT_LOCK;
    thread->wait_object = lock;
    thread->completed = 0;
    queue_append(&locks[lock].waiters, current);
    block_caller();
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!valid_lock(lock))
        return -K_EINVAL;
    if (!ready_caller() || locks[lock].owner != current)
        return -K_EPERM;
    hand_off_lock(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    int i;
    if (!valid_lock(lock))
        return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].waiters.count != 0)
        return -K_EBUSY;
    /* A condition sleeper still needs this lock for its eventual return. */
    for (i = 0; i < K_MAX_THREADS; ++i)
        if (threads[i].wait_kind == WAIT_COND &&
            threads[i].wait_lock == lock)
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
            conds[cond].used = 1;
            conds[cond].waiters.count = 0;
            return cond;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    thread_entry *thread;
    if (!valid_cond(cond) || !valid_lock(lock) || !ready_caller())
        return -K_EINVAL;
    thread = &threads[current];
    if (thread->wait_kind == WAIT_COND &&
        thread->wait_object == cond && thread->wait_lock == lock) {
        if (thread->completed && locks[lock].owner == current) {
            clear_wait(thread);
            return 0;
        }
        block_caller();
        return K_PENDING;
    }
    if (thread->wait_kind != WAIT_NONE || locks[lock].owner != current)
        return -K_EINVAL;
    thread->wait_kind = WAIT_COND;
    thread->wait_object = cond;
    thread->wait_lock = lock;
    thread->completed = 0;
    queue_append(&conds[cond].waiters, current);
    block_caller();
    hand_off_lock(lock);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int tid, lock;
    if (!valid_cond(cond))
        return 0;
    tid = queue_pop(&conds[cond].waiters);
    if (tid == K_TID_NONE)
        return 0;
    lock = threads[tid].wait_lock;
    queue_prepend(&locks[lock].waiters, tid);
    if (locks[lock].owner == K_TID_NONE)
        hand_off_lock(lock);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int waiters[K_MAX_THREADS];
    int count = 0, i;
    if (!valid_cond(cond))
        return 0;
    while (conds[cond].waiters.count != 0)
        waiters[count++] = queue_pop(&conds[cond].waiters);
    /* Reverse insertion preserves FIFO within the newly prepended group. */
    for (i = count; i > 0; --i) {
        int tid = waiters[i - 1];
        queue_prepend(&locks[threads[tid].wait_lock].waiters, tid);
    }
    /* With different free locks, readiness also follows condition FIFO. */
    for (i = 0; i < count; ++i) {
        int lock = threads[waiters[i]].wait_lock;
        if (locks[lock].owner == K_TID_NONE)
            hand_off_lock(lock);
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
        if (threads[i].wait_kind == WAIT_COND &&
            threads[i].wait_object == cond)
            return -K_EBUSY;
    conds[cond].used = 0;
    return 0;
}
