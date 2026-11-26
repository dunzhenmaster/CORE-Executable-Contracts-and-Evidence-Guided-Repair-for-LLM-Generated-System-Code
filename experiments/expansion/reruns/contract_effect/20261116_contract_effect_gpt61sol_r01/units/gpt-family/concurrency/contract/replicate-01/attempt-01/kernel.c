#include "kernel.h"

/* Every queue contains thread ids, and hence needs at most K_MAX_THREADS slots. */
typedef struct {
    int ids[K_MAX_THREADS];
    int count;
} queue;

enum pending_kind { P_NONE, P_LOCK, P_COND, P_JOIN };

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;
    enum pending_kind pending;
    int lock;
    int cond;
    int target;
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

static int pop(queue *q)
{
    int tid;
    if (q->count == 0)
        return K_TID_NONE;
    tid = q->ids[0];
    remove_id(q, tid);
    return tid;
}

static int valid_thread(int tid)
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

static int active_step(void)
{
    return current >= 0 && current < K_MAX_THREADS &&
           threads[current].state == K_READY;
}

static void make_ready(int tid)
{
    threads[tid].state = K_READY;
    append(&ready, tid);
}

static void block_current(void)
{
    remove_id(&ready, current);
    threads[current].state = K_BLOCKED;
}

/* Ownership is installed before the recipient is made runnable. */
static void handoff(int lock)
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

static void release_owned(int lock)
{
    locks[lock].owner = K_TID_NONE;
    handoff(lock);
}

void k_init(void)
{
    int i;
    ready = (queue){0};
    current = K_TID_NONE;
    running = 0;
    for (i = 0; i < K_MAX_THREADS; ++i)
        threads[i] = (thread_entry){0};
    for (i = 0; i < K_MAX_LOCKS; ++i)
        locks[i] = (lock_entry){.owner = K_TID_NONE};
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
            threads[i] = (thread_entry){
                .fn = fn, .arg = arg, .state = K_READY,
                .lock = K_HANDLE_NONE, .cond = K_HANDLE_NONE,
                .target = K_TID_NONE
            };
            append(&ready, i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    return valid_thread(tid) ? threads[tid].state : K_UNUSED;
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
    /* A nested scheduler must not replace the outer callback's context. */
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
        if (threads[tid].state == K_READY) {
            remove_id(&ready, tid);
            append(&ready, tid);
        }
        current = K_TID_NONE;
    }
    running = 0;
    return steps;
}

void k_yield(void)
{
    if (active_step()) {
        remove_id(&ready, current);
        append(&ready, current);
    }
}

void k_exit(void)
{
    int tid;
    if (!active_step())
        return;
    remove_id(&ready, current);
    threads[current].state = K_EXITED;
    while ((tid = pop(&threads[current].joiners)) != K_TID_NONE) {
        /* Latch completion even if the exited slot is reused before retry. */
        threads[tid].completed = 1;
        make_ready(tid);
    }
}

int k_join(int tid)
{
    thread_entry *t;
    if (!active_step() || !valid_thread(tid) || tid == current)
        return -K_EINVAL;
    t = &threads[current];
    if ((t->pending == P_JOIN && t->target == tid && t->completed) ||
        threads[tid].state == K_EXITED) {
        t->pending = P_NONE;
        t->completed = 0;
        return 0;
    }
    t->pending = P_JOIN;
    t->target = tid;
    t->completed = 0;
    append(&threads[tid].joiners, current);
    block_current();
    return K_PENDING;
}

int k_lock_create(void)
{
    int i;
    for (i = 0; i < K_MAX_LOCKS; ++i) {
        if (!locks[i].used) {
            locks[i] = (lock_entry){.used = 1, .owner = K_TID_NONE};
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    if (!active_step() || !valid_lock(lock))
        return -K_EINVAL;
    if (locks[lock].owner == K_TID_NONE || locks[lock].owner == current) {
        locks[lock].owner = current;
        if (threads[current].pending == P_LOCK && threads[current].lock == lock)
            threads[current].pending = P_NONE;
        return 0;
    }
    threads[current].pending = P_LOCK;
    threads[current].lock = lock;
    append(&locks[lock].waiters, current);
    block_current();
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!active_step() || !valid_lock(lock))
        return -K_EINVAL;
    if (locks[lock].owner != current)
        return -K_EPERM;
    release_owned(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!valid_lock(lock))
        return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].waiters.count != 0)
        return -K_EBUSY;
    locks[lock] = (lock_entry){.owner = K_TID_NONE};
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
            conds[i] = (cond_entry){.used = 1};
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    thread_entry *t;
    if (!active_step() || !valid_cond(cond) || !valid_lock(lock))
        return -K_EINVAL;
    if (locks[lock].owner != current)
        return -K_EINVAL;
    t = &threads[current];
    if (t->pending == P_COND && t->cond == cond && t->lock == lock &&
        t->completed) {
        t->pending = P_NONE;
        t->completed = 0;
        return 0;
    }
    t->pending = P_COND;
    t->cond = cond;
    t->lock = lock;
    t->completed = 0;
    append(&conds[cond].waiters, current);
    block_current();
    release_owned(lock);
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
    threads[tid].completed = 1;
    prepend(&locks[lock].waiters, tid);
    handoff(lock);
    return 0;
}

int k_cond_broadcast(int cond)
{
    queue moved;
    int i, tid;
    if (!valid_cond(cond))
        return -K_EINVAL;
    moved = conds[cond].waiters;
    conds[cond].waiters = (queue){0};
    /* Build the entire prefix before granting any free lock. Reverse insertion
       preserves FIFO within that prefix, including the free-lock case. */
    for (i = moved.count; i > 0; --i) {
        tid = moved.ids[i - 1];
        threads[tid].completed = 1;
        prepend(&locks[threads[tid].lock].waiters, tid);
    }
    /* First recipients of different free locks also become READY in FIFO order. */
    for (i = 0; i < moved.count; ++i) {
        tid = moved.ids[i];
        handoff(threads[tid].lock);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!valid_cond(cond))
        return -K_EINVAL;
    if (conds[cond].waiters.count != 0)
        return -K_EBUSY;
    conds[cond] = (cond_entry){0};
    return 0;
}
