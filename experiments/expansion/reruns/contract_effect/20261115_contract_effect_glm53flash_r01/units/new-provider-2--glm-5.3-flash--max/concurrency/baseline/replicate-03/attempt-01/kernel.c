#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in the fixed tables below; no allocator, no threads,
 * no signals.
 *
 * Scheduling: every time a thread becomes READY it gets a monotonically
 * increasing sequence number; the READY thread with the smallest sequence
 * number (ties broken by the lower tid) runs next, which is exactly the
 * FIFO "READY the longest runs next" policy. A thread that returns from its
 * function is re-stamped at the end of its step, i.e. it goes to the back of
 * the READY queue; k_yield() therefore needs no state of its own.
 *
 * Blocking: a blocking call that cannot complete records a pending operation
 * on the calling thread, marks it K_BLOCKED and returns K_PENDING. The step
 * ends when the thread function returns; the kernel re-invokes the thread
 * later and the same call then either completes (pending granted) or blocks
 * again.
 *
 * Locks: ownership is handed to the longest-waiting queued waiter directly at
 * release time, so a woken thread can never be overtaken by a thread that is
 * merely READY. A condition waiter that is signalled is moved to the front of
 * its lock's queue (or takes ownership immediately when the lock is free, so
 * it still cannot be overtaken).
 */

enum { PEND_NONE = 0, PEND_LOCK, PEND_COND, PEND_JOIN };

struct k_thread {
    k_thread_fn fn;
    void *arg;
    int state;                /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED  */
    unsigned long ready_seq;  /* when the thread last became READY          */
    int pend_kind;
    int pend_obj;             /* lock handle / cond handle / join target    */
    int pend_lock;            /* for PEND_COND: the associated lock         */
    int pend_granted;         /* op satisfied: the retried call completes   */
    int pend_failed;          /* associated lock vanished: retry -K_EINVAL  */
};

struct k_lock {
    int used;
    int owner;                /* tid, or -1 when free                       */
    int nwait;
    int wait[K_MAX_THREADS];  /* wait[0] receives the lock first            */
};

struct k_cond {
    int used;
    int nwait;
    int wait[K_MAX_THREADS];  /* FIFO: wait[0] has waited the longest       */
};

static struct k_thread k_threads[K_MAX_THREADS];
static struct k_lock k_locks[K_MAX_LOCKS];
static struct k_cond k_conds[K_MAX_CONDS];
static int k_cur = K_TID_NONE; /* thread being invoked, K_TID_NONE outside */
static unsigned long k_seq;

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static int tid_ok(int tid)
{
    return tid >= 0 && tid < K_MAX_THREADS;
}

static int lock_ok(int l)
{
    return l >= 0 && l < K_MAX_LOCKS && k_locks[l].used;
}

static int cond_ok(int c)
{
    return c >= 0 && c < K_MAX_CONDS && k_conds[c].used;
}

/* Mark a thread READY and stamp it: the back of the READY queue. */
static void ready_back(int tid)
{
    k_threads[tid].state = K_READY;
    k_threads[tid].ready_seq = ++k_seq;
}

/* Make a blocked thread runnable; an already READY thread keeps its place. */
static void wake(int tid)
{
    if (k_threads[tid].state == K_BLOCKED)
        ready_back(tid);
}

static void pend_clear(struct k_thread *t)
{
    t->pend_kind = PEND_NONE;
    t->pend_obj = -1;
    t->pend_lock = -1;
    t->pend_granted = 0;
    t->pend_failed = 0;
}

static void lockq_append(int l, int tid)
{
    struct k_lock *lk = &k_locks[l];
    lk->wait[lk->nwait++] = tid;
}

static void lockq_prepend(int l, int tid)
{
    struct k_lock *lk = &k_locks[l];
    for (int i = lk->nwait; i > 0; i--)
        lk->wait[i] = lk->wait[i - 1];
    lk->wait[0] = tid;
    lk->nwait++;
}

static void lockq_remove(int l, int tid)
{
    struct k_lock *lk = &k_locks[l];
    for (int i = 0; i < lk->nwait; i++) {
        if (lk->wait[i] == tid) {
            for (int j = i; j < lk->nwait - 1; j++)
                lk->wait[j] = lk->wait[j + 1];
            lk->nwait--;
            return;
        }
    }
}

static void condq_remove(int c, int tid)
{
    struct k_cond *cv = &k_conds[c];
    for (int i = 0; i < cv->nwait; i++) {
        if (cv->wait[i] == tid) {
            for (int j = i; j < cv->nwait - 1; j++)
                cv->wait[j] = cv->wait[j + 1];
            cv->nwait--;
            return;
        }
    }
}

/* Hand lock l over to its longest-waiting queued waiter, if any. */
static void lock_handoff(int l)
{
    struct k_lock *lk = &k_locks[l];
    if (lk->nwait == 0) {
        lk->owner = -1;
        return;
    }
    int w = lk->wait[0];
    for (int j = 1; j < lk->nwait; j++)
        lk->wait[j - 1] = lk->wait[j];
    lk->nwait--;
    lk->owner = w;
    k_threads[w].pend_granted = 1;
    k_threads[w].pend_failed = 0;
    wake(w);
}

/* Release lock l on behalf of the current thread. */
static void do_release(int l)
{
    struct k_thread *t = &k_threads[k_cur];
    if ((t->pend_kind == PEND_LOCK && t->pend_obj == l) ||
        (t->pend_kind == PEND_COND && t->pend_lock == l))
        pend_clear(t);
    lock_handoff(l);
}

/* ------------------------------------------------------------------ */
/* threads                                                             */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    for (int i = 0; i < K_MAX_THREADS; i++) {
        k_threads[i].fn = 0;
        k_threads[i].arg = 0;
        k_threads[i].state = K_UNUSED;
        k_threads[i].ready_seq = 0;
        pend_clear(&k_threads[i]);
    }
    for (int l = 0; l < K_MAX_LOCKS; l++) {
        k_locks[l].used = 0;
        k_locks[l].owner = -1;
        k_locks[l].nwait = 0;
    }
    for (int c = 0; c < K_MAX_CONDS; c++) {
        k_conds[c].used = 0;
        k_conds[c].nwait = 0;
    }
    k_cur = K_TID_NONE;
    k_seq = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    if (fn == 0)
        return K_TID_NONE;
    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (k_threads[i].state == K_UNUSED || k_threads[i].state == K_EXITED) {
            k_threads[i].fn = fn;
            k_threads[i].arg = arg;
            pend_clear(&k_threads[i]);
            ready_back(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (!tid_ok(tid))
        return K_UNUSED;
    return k_threads[tid].state;
}

int k_current(void)
{
    return k_cur;
}

int k_run(int max_steps)
{
    if (max_steps < 0)
        return -1;
    int done = 0;
    while (done < max_steps) {
        int next = -1;
        for (int i = 0; i < K_MAX_THREADS; i++) {
            if (k_threads[i].state != K_READY)
                continue;
            if (next < 0 || k_threads[i].ready_seq < k_threads[next].ready_seq)
                next = i; /* ascending scan keeps the lower tid on a tie */
        }
        if (next < 0)
            break; /* nothing READY: blocked threads stay blocked */
        k_cur = next;
        k_threads[next].fn(k_threads[next].arg);
        k_cur = K_TID_NONE;
        if (k_threads[next].state == K_READY)
            ready_back(next); /* simple return: back of the READY queue */
        done++;
    }
    return done;
}

void k_yield(void)
{
    /* A returning thread is re-stamped at the end of its step anyway, so
     * "stay READY, back of the queue" needs no extra state here; a thread
     * that blocked or exited earlier in this step keeps that state. */
}

void k_exit(void)
{
    if (k_cur == K_TID_NONE)
        return;
    int t = k_cur;
    for (int l = 0; l < K_MAX_LOCKS; l++)
        if (k_locks[l].used)
            lockq_remove(l, t);
    for (int c = 0; c < K_MAX_CONDS; c++)
        if (k_conds[c].used)
            condq_remove(c, t);
    pend_clear(&k_threads[t]);
    k_threads[t].state = K_EXITED;
    for (int j = 0; j < K_MAX_THREADS; j++)
        if (k_threads[j].pend_kind == PEND_JOIN && k_threads[j].pend_obj == t)
            wake(j);
}

int k_join(int tid)
{
    if (!tid_ok(tid) || k_threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (k_cur == K_TID_NONE)
        return k_threads[tid].state == K_EXITED ? 0 : -K_EINVAL;
    if (tid == k_cur)
        return -K_EINVAL;
    struct k_thread *t = &k_threads[k_cur];
    if (t->pend_kind == PEND_JOIN && t->pend_obj == tid) {
        if (k_threads[tid].state == K_EXITED) {
            pend_clear(t);
            return 0;
        }
        t->state = K_BLOCKED; /* still waiting for the target to exit */
        return K_PENDING;
    }
    if (t->pend_kind != PEND_NONE)
        return -K_EINVAL;
    if (k_threads[tid].state == K_EXITED)
        return 0;
    t->pend_kind = PEND_JOIN;
    t->pend_obj = tid;
    t->pend_granted = 0;
    t->pend_failed = 0;
    t->state = K_BLOCKED;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void)
{
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        if (!k_locks[i].used) {
            k_locks[i].used = 1;
            k_locks[i].owner = -1;
            k_locks[i].nwait = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    if (!lock_ok(lock))
        return -K_EINVAL;
    if (k_cur == K_TID_NONE)
        return -K_EINVAL;
    struct k_thread *t = &k_threads[k_cur];
    struct k_lock *lk = &k_locks[lock];
    if (t->pend_kind == PEND_LOCK && t->pend_obj == lock) {
        if (t->pend_granted) { /* ownership was handed over: complete it */
            pend_clear(t);
            return 0;
        }
        t->state = K_BLOCKED; /* still queued; keep the queue place */
        return K_PENDING;
    }
    if (lk->owner == k_cur)
        return 0; /* already owned */
    if (t->pend_kind != PEND_NONE)
        return -K_EINVAL;
    if (lk->owner == -1) {
        lk->owner = k_cur;
        return 0;
    }
    lockq_append(lock, k_cur);
    t->pend_kind = PEND_LOCK;
    t->pend_obj = lock;
    t->pend_granted = 0;
    t->pend_failed = 0;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!lock_ok(lock))
        return -K_EINVAL;
    if (k_cur == K_TID_NONE || k_locks[lock].owner != k_cur)
        return -K_EPERM;
    do_release(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_ok(lock))
        return -K_EINVAL;
    if (k_locks[lock].owner != -1 || k_locks[lock].nwait > 0)
        return -K_EBUSY;
    k_locks[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_ok(lock))
        return K_TID_NONE;
    return k_locks[lock].owner; /* -1 == K_TID_NONE when free */
}

/* ------------------------------------------------------------------ */
/* condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void)
{
    for (int i = 0; i < K_MAX_CONDS; i++) {
        if (!k_conds[i].used) {
            k_conds[i].used = 1;
            k_conds[i].nwait = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

/* Move cond waiter w to the front of its lock's queue and make it READY;
 * when its lock is free it takes ownership right away. */
static void cond_handoff_one(int w)
{
    struct k_thread *wt = &k_threads[w];
    int l = wt->pend_lock;
    if (lock_ok(l) && k_locks[l].owner == -1) {
        k_locks[l].owner = w;
        wt->pend_granted = 1;
        wt->pend_failed = 0;
    } else if (lock_ok(l)) {
        lockq_prepend(l, w);
    } else {
        wt->pend_failed = 1; /* its lock no longer exists */
    }
    wake(w);
}

int k_cond_wait(int cond, int lock)
{
    if (!cond_ok(cond) || !lock_ok(lock))
        return -K_EINVAL;
    if (k_cur == K_TID_NONE)
        return -K_EINVAL;
    struct k_thread *t = &k_threads[k_cur];
    if (t->pend_kind == PEND_COND && t->pend_obj == cond &&
        t->pend_lock == lock) {
        if (t->pend_failed) {
            pend_clear(t);
            return -K_EINVAL;
        }
        if (t->pend_granted) { /* the lock came back: wait completes */
            pend_clear(t);
            return 0;
        }
        t->state = K_BLOCKED; /* lock not released yet; keep queue place */
        return K_PENDING;
    }
    if (t->pend_kind != PEND_NONE)
        return -K_EINVAL;
    if (k_locks[lock].owner != k_cur)
        return -K_EINVAL; /* must be called by the owner of the lock */
    do_release(lock); /* release with the usual handoff to lock waiters */
    struct k_cond *cv = &k_conds[cond];
    cv->wait[cv->nwait++] = k_cur;
    t->pend_kind = PEND_COND;
    t->pend_obj = cond;
    t->pend_lock = lock;
    t->pend_granted = 0;
    t->pend_failed = 0;
    t->state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    if (!cond_ok(cond))
        return -K_EINVAL;
    struct k_cond *cv = &k_conds[cond];
    if (cv->nwait == 0)
        return 0;
    int w = cv->wait[0];
    for (int j = 1; j < cv->nwait; j++)
        cv->wait[j - 1] = cv->wait[j];
    cv->nwait--;
    cond_handoff_one(w);
    return 0;
}

int k_cond_broadcast(int cond)
{
    if (!cond_ok(cond))
        return -K_EINVAL;
    struct k_cond *cv = &k_conds[cond];
    int n = cv->nwait;
    if (n == 0)
        return 0;
    int popped[K_MAX_THREADS];
    for (int j = 0; j < n; j++)
        popped[j] = cv->wait[j];
    cv->nwait = 0;
    /* First the waiters whose lock is free take ownership, oldest first. */
    int rest[K_MAX_THREADS];
    int nr = 0;
    for (int j = 0; j < n; j++) {
        struct k_thread *wt = &k_threads[popped[j]];
        int l = wt->pend_lock;
        if (lock_ok(l) && k_locks[l].owner == -1) {
            k_locks[l].owner = popped[j];
            wt->pend_granted = 1;
            wt->pend_failed = 0;
            wake(popped[j]);
        } else {
            rest[nr++] = popped[j];
        }
    }
    /* The rest go to the front of their lock's queue; prepending in reverse
     * order leaves the oldest waiter at the very front (FIFO). */
    for (int j = nr - 1; j >= 0; j--) {
        struct k_thread *wt = &k_threads[rest[j]];
        int l = wt->pend_lock;
        if (lock_ok(l))
            lockq_prepend(l, rest[j]);
        else
            wt->pend_failed = 1;
        wake(rest[j]);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_ok(cond))
        return -K_EINVAL;
    if (k_conds[cond].nwait > 0)
        return -K_EBUSY;
    k_conds[cond].used = 0;
    return 0;
}
