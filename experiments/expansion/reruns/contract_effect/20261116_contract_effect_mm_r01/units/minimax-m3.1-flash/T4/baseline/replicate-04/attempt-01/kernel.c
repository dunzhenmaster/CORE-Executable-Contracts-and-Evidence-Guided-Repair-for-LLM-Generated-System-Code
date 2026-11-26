#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * Scheduling is done by scanning the thread table for the READY thread with the
 * smallest (age, tid) pair, where the age is a monotonically increasing counter
 * refreshed every time a thread enters the READY state.
 *
 * Blocking operations are re-executed by the thread itself: a blocking call
 * registers the intent of the caller, blocks it, and returns K_PENDING.  When
 * the thread is scheduled again its function runs from the top and the pending
 * operation is retried; the kernel state carries the "already queued" /
 * "already granted" information so that a retry never duplicates a queue entry.
 */

#define K_P_NONE     0
#define K_P_ACQUIRE  1
#define K_P_CONDWAIT 2
#define K_P_JOIN     3

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;          /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    unsigned long age;  /* scheduling age while READY */
    int pending;        /* K_P_* */
    int pend_cond;
    int pend_lock;
    int grant_cond;     /* condition this thread was signalled for */
    int grant_lock;     /* lock handed over together with the signal */
    int joiners[K_MAX_THREADS];
    int joiner_count;
} k_thread_slot;

typedef struct {
    int used;
    int owner;
    int acq[K_MAX_THREADS];    /* threads blocked in k_lock_acquire */
    int acq_count;
    int granted[K_MAX_THREADS]; /* threads woken by a condition signal */
    int granted_count;
} k_lock_slot;

typedef struct {
    int used;
    int waiters[K_MAX_THREADS];
    int waiter_count;
} k_cond_slot;

static k_thread_slot g_threads[K_MAX_THREADS];
static k_lock_slot g_locks[K_MAX_LOCKS];
static k_cond_slot g_conds[K_MAX_CONDS];
static int g_current = K_TID_NONE;
static unsigned long g_age;

static void list_push(int *arr, int *count, int v)
{
    if (*count < K_MAX_THREADS) {
        arr[*count] = v;
        (*count)++;
    }
}

static int list_contains(const int *arr, int count, int v)
{
    for (int i = 0; i < count; i++) {
        if (arr[i] == v) {
            return 1;
        }
    }
    return 0;
}

static void list_remove(int *arr, int *count, int v)
{
    for (int i = 0; i < *count; i++) {
        if (arr[i] == v) {
            for (int j = i; j + 1 < *count; j++) {
                arr[j] = arr[j + 1];
            }
            (*count)--;
            return;
        }
    }
}

static int list_pop_front(int *arr, int *count)
{
    if (*count == 0) {
        return K_TID_NONE;
    }
    int v = arr[0];
    for (int i = 0; i + 1 < *count; i++) {
        arr[i] = arr[i + 1];
    }
    (*count)--;
    return v;
}

static void make_ready(int tid)
{
    g_threads[tid].state = K_READY;
    g_threads[tid].age = ++g_age;
}

static void block_current(void)
{
    if (g_current != K_TID_NONE) {
        g_threads[g_current].state = K_BLOCKED;
    }
}

static int lock_valid(int lock)
{
    return lock >= 0 && lock < K_MAX_LOCKS && g_locks[lock].used;
}

static int cond_valid(int cond)
{
    return cond >= 0 && cond < K_MAX_CONDS && g_conds[cond].used;
}

/* Hand the lock over to the first woken thread, else to the first queued one. */
static void lock_pass_on(k_lock_slot *lk)
{
    lk->owner = K_TID_NONE;

    int w = K_TID_NONE;
    if (lk->granted_count > 0) {
        w = list_pop_front(lk->granted, &lk->granted_count);
    } else if (lk->acq_count > 0) {
        w = list_pop_front(lk->acq, &lk->acq_count);
    }
    if (w != K_TID_NONE) {
        lk->owner = w;
        g_threads[w].pending = K_P_NONE;
        make_ready(w);
    }
}

/* A waiter of a condition has been signalled: it gets the lock it waits on. */
static void grant_waiter(int waiter, int cond)
{
    k_thread_slot *t = &g_threads[waiter];
    int lock = t->pend_lock;

    t->grant_cond = cond;
    t->grant_lock = lock;
    t->pending = K_P_NONE;

    if (!lock_valid(lock)) {
        return;
    }
    k_lock_slot *lk = &g_locks[lock];
    if (lk->owner == K_TID_NONE) {
        lk->owner = waiter;
    } else if (!list_contains(lk->granted, lk->granted_count, waiter)) {
        list_push(lk->granted, &lk->granted_count, waiter);
    }
    make_ready(waiter);
}

static int pick_ready(void)
{
    int best = K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state != K_READY) {
            continue;
        }
        if (best == K_TID_NONE || g_threads[i].age < g_threads[best].age) {
            best = i;
        }
    }
    return best;
}

void k_init(void)
{
    for (int i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_threads[i].state = K_UNUSED;
        g_threads[i].age = 0;
        g_threads[i].pending = K_P_NONE;
        g_threads[i].pend_cond = K_HANDLE_NONE;
        g_threads[i].pend_lock = K_HANDLE_NONE;
        g_threads[i].grant_cond = K_HANDLE_NONE;
        g_threads[i].grant_lock = K_HANDLE_NONE;
        g_threads[i].joiner_count = 0;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].acq_count = 0;
        g_locks[i].granted_count = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].waiter_count = 0;
    }
    g_current = K_TID_NONE;
    g_age = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    if (fn == NULL) {
        return K_TID_NONE;
    }

    int slot = K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_UNUSED) {
            slot = i;
            break;
        }
    }
    if (slot == K_TID_NONE) {
        for (int i = 0; i < K_MAX_THREADS; i++) {
            if (g_threads[i].state == K_EXITED) {
                slot = i;
                break;
            }
        }
    }
    if (slot == K_TID_NONE) {
        return K_TID_NONE;
    }

    k_thread_slot *t = &g_threads[slot];
    t->fn = fn;
    t->arg = arg;
    t->pending = K_P_NONE;
    t->pend_cond = K_HANDLE_NONE;
    t->pend_lock = K_HANDLE_NONE;
    t->grant_cond = K_HANDLE_NONE;
    t->grant_lock = K_HANDLE_NONE;
    t->joiner_count = 0;
    make_ready(slot);
    return slot;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS) {
        return K_UNUSED;
    }
    return g_threads[tid].state;
}

int k_current(void)
{
    return g_current;
}

int k_run(int max_steps)
{
    if (max_steps < 0) {
        return -1;
    }

    int steps = 0;
    while (steps < max_steps) {
        int tid = pick_ready();
        if (tid == K_TID_NONE) {
            break;
        }

        g_current = tid;
        g_threads[tid].fn(g_threads[tid].arg);
        g_current = K_TID_NONE;
        steps++;

        if (g_threads[tid].state == K_READY) {
            /* returned (or yielded): goes to the back of the READY queue */
            g_threads[tid].age = ++g_age;
        }
    }
    return steps;
}

void k_yield(void)
{
    if (g_current == K_TID_NONE) {
        return;
    }
    g_threads[g_current].state = K_READY;
    g_threads[g_current].age = ++g_age;
}

void k_exit(void)
{
    int cur = g_current;
    if (cur == K_TID_NONE) {
        return;
    }

    for (int i = 0; i < K_MAX_LOCKS; i++) {
        k_lock_slot *lk = &g_locks[i];
        list_remove(lk->acq, &lk->acq_count, cur);
        list_remove(lk->granted, &lk->granted_count, cur);
        if (lk->used && lk->owner == cur) {
            lock_pass_on(lk);
        }
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        list_remove(g_conds[i].waiters, &g_conds[i].waiter_count, cur);
    }

    g_threads[cur].state = K_EXITED;
    g_threads[cur].pending = K_P_NONE;
    g_threads[cur].grant_cond = K_HANDLE_NONE;
    g_threads[cur].grant_lock = K_HANDLE_NONE;

    int n = g_threads[cur].joiner_count;
    for (int i = 0; i < n; i++) {
        int j = g_threads[cur].joiners[i];
        g_threads[j].pending = K_P_NONE;
        make_ready(j);
    }
    g_threads[cur].joiner_count = 0;
}

int k_join(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS || g_threads[tid].state == K_UNUSED) {
        return -K_EINVAL;
    }
    int cur = g_current;
    if (cur == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (tid == cur) {
        return -K_EINVAL;
    }
    if (g_threads[tid].state == K_EXITED) {
        return 0;
    }

    k_thread_slot *me = &g_threads[cur];
    if (!list_contains(g_threads[tid].joiners, g_threads[tid].joiner_count, cur)) {
        list_push(g_threads[tid].joiners, &g_threads[tid].joiner_count, cur);
    }
    me->pending = K_P_JOIN;
    me->pend_lock = tid;
    block_current();
    return K_PENDING;
}

int k_lock_create(void)
{
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].acq_count = 0;
            g_locks[i].granted_count = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    int cur = g_current;
    if (cur == K_TID_NONE) {
        return -K_EINVAL;
    }

    k_lock_slot *lk = &g_locks[lock];
    k_thread_slot *t = &g_threads[cur];

    if (lk->owner == cur) {
        return 0;
    }

    if (t->pending == K_P_CONDWAIT && t->pend_lock == lock &&
        t->grant_cond == K_HANDLE_NONE) {
        /* waiting for a condition: the lock must not be taken meanwhile */
        block_current();
        return K_PENDING;
    }

    if (t->grant_cond != K_HANDLE_NONE && t->grant_lock == lock) {
        /* woken by a signal: the lock is handed over when it is released */
        if (lk->owner == K_TID_NONE) {
            list_remove(lk->granted, &lk->granted_count, cur);
            lk->owner = cur;
            return 0;
        }
        block_current();
        return K_PENDING;
    }

    if (lk->owner == K_TID_NONE) {
        lk->owner = cur;
        return 0;
    }

    if (!list_contains(lk->acq, lk->acq_count, cur)) {
        list_push(lk->acq, &lk->acq_count, cur);
    }
    t->pending = K_P_ACQUIRE;
    t->pend_lock = lock;
    block_current();
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    int cur = g_current;
    if (cur == K_TID_NONE) {
        return -K_EINVAL;
    }
    k_lock_slot *lk = &g_locks[lock];
    if (lk->owner != cur) {
        return -K_EPERM;
    }
    lock_pass_on(lk);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    k_lock_slot *lk = &g_locks[lock];
    if (lk->owner != K_TID_NONE || lk->acq_count > 0 || lk->granted_count > 0) {
        return -K_EBUSY;
    }
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].pending == K_P_CONDWAIT && g_threads[i].pend_lock == lock) {
            return -K_EBUSY;
        }
    }
    lk->used = 0;
    lk->owner = K_TID_NONE;
    lk->acq_count = 0;
    lk->granted_count = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock)) {
        return K_TID_NONE;
    }
    return g_locks[lock].owner;
}

int k_cond_create(void)
{
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].waiter_count = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    if (!cond_valid(cond) || !lock_valid(lock)) {
        return -K_EINVAL;
    }
    int cur = g_current;
    if (cur == K_TID_NONE) {
        return -K_EINVAL;
    }

    k_thread_slot *t = &g_threads[cur];
    k_lock_slot *lk = &g_locks[lock];

    if (t->grant_cond == cond && t->grant_lock == lock) {
        /* the condition was signalled: the wait ends once the lock is held */
        if (lk->owner == cur) {
            t->grant_cond = K_HANDLE_NONE;
            t->grant_lock = K_HANDLE_NONE;
            t->pending = K_P_NONE;
            return 0;
        }
        block_current();
        return K_PENDING;
    }

    if (t->pending == K_P_CONDWAIT && t->pend_cond == cond && t->pend_lock == lock &&
        t->grant_cond == K_HANDLE_NONE) {
        /* retry of a wait that is still pending */
        block_current();
        return K_PENDING;
    }

    if (lk->owner != cur) {
        return -K_EINVAL;
    }

    lock_pass_on(lk);

    t->pending = K_P_CONDWAIT;
    t->pend_cond = cond;
    t->pend_lock = lock;
    t->grant_cond = K_HANDLE_NONE;
    if (!list_contains(g_conds[cond].waiters, g_conds[cond].waiter_count, cur)) {
        list_push(g_conds[cond].waiters, &g_conds[cond].waiter_count, cur);
    }
    block_current();
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    if (!cond_valid(cond)) {
        return -K_EINVAL;
    }
    k_cond_slot *c = &g_conds[cond];
    if (c->waiter_count == 0) {
        return 0;
    }
    int waiter = list_pop_front(c->waiters, &c->waiter_count);
    grant_waiter(waiter, cond);
    return 0;
}

int k_cond_broadcast(int cond)
{
    if (!cond_valid(cond)) {
        return -K_EINVAL;
    }
    k_cond_slot *c = &g_conds[cond];

    int waiters[K_MAX_THREADS];
    int n = c->waiter_count;
    for (int i = 0; i < n; i++) {
        waiters[i] = c->waiters[i];
    }
    c->waiter_count = 0;

    for (int i = 0; i < n; i++) {
        grant_waiter(waiters[i], cond);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond)) {
        return -K_EINVAL;
    }
    if (g_conds[cond].waiter_count > 0) {
        return -K_EBUSY;
    }
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].pending == K_P_CONDWAIT && g_threads[i].pend_cond == cond) {
            return -K_EBUSY;
        }
    }
    g_conds[cond].used = 0;
    return 0;
}
