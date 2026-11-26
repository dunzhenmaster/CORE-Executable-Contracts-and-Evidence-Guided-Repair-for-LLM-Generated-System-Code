#include <string.h>

#include "kernel.h"

/*
 * Deterministic cooperative kernel. All bookkeeping lives in the fixed tables
 * and static variables below: no allocator, no threads, no signals.
 */

struct k_thread {
    int state;                 /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;
    int wait_cond;             /* cond handle while in a cond queue, else -1 */
    int wait_lock;             /* lock handed to k_cond_wait, else -1       */
    int join_target;           /* tid blocked joining, else -1              */
    int joiners[K_MAX_THREADS]; /* FIFO of threads joining this thread      */
    int njoiners;
};

struct k_lock {
    int in_use;
    int owner;                 /* tid, or K_TID_NONE */
    int q[K_MAX_THREADS];      /* FIFO wait queue */
    int n;
};

struct k_cond {
    int in_use;
    int q[K_MAX_THREADS];      /* FIFO wait queue */
    int n;
};

static struct k_thread T[K_MAX_THREADS];
static struct k_lock L[K_MAX_LOCKS];
static struct k_cond C[K_MAX_CONDS];

static int ready[K_MAX_THREADS]; /* READY FIFO queue */
static int nr;
static int cur;                  /* tid inside a step, else K_TID_NONE */

/* ------------------------------------------------------------------ */
/* Small table helpers                                                */
/* ------------------------------------------------------------------ */

static int in_step(void)
{
    return cur != K_TID_NONE;
}

static int lock_valid(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && L[h].in_use;
}

static int cond_valid(int h)
{
    return h >= 0 && h < K_MAX_CONDS && C[h].in_use;
}

static void ready_add(int tid)
{
    for (int i = 0; i < nr; i++) {
        if (ready[i] == tid) return; /* never twice */
    }
    ready[nr++] = tid;
}

static void ready_remove(int tid)
{
    int w = 0;
    for (int i = 0; i < nr; i++) {
        if (ready[i] != tid) ready[w++] = ready[i];
    }
    nr = w;
}

static int lock_q_contains(int h, int tid)
{
    for (int i = 0; i < L[h].n; i++) {
        if (L[h].q[i] == tid) return 1;
    }
    return 0;
}

/*
 * Contract section 5.3: a releasing owner hands ownership directly to the
 * longest-waiting queued thread (which becomes READY); otherwise the lock
 * becomes free.
 */
static void lock_handoff(int h)
{
    struct k_lock *lk = &L[h];

    if (lk->n > 0) {
        int w = lk->q[0];
        for (int i = 1; i < lk->n; i++) lk->q[i - 1] = lk->q[i];
        lk->n--;
        lk->owner = w;
        T[w].state = K_READY;
        ready_add(w);
    } else {
        lk->owner = K_TID_NONE;
    }
}

/* ------------------------------------------------------------------ */
/* Threads and scheduling                                             */
/* ------------------------------------------------------------------ */

void k_init(void)
{
    memset(T, 0, sizeof(T));
    memset(L, 0, sizeof(L));
    memset(C, 0, sizeof(C));
    nr = 0;
    cur = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    if (fn == NULL) return K_TID_NONE;

    for (int i = 0; i < K_MAX_THREADS; i++) {
        if (T[i].state == K_UNUSED) {
            memset(&T[i], 0, sizeof(T[i]));
            T[i].state = K_READY;
            T[i].fn = fn;
            T[i].arg = arg;
            T[i].wait_cond = -1;
            T[i].wait_lock = -1;
            T[i].join_target = -1;
            ready_add(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return T[tid].state;
}

int k_current(void)
{
    return cur;
}

int k_run(int max_steps)
{
    int done;

    if (max_steps < 0) return -1;

    done = 0;
    while (done < max_steps) {
        if (nr == 0) break;                 /* no READY thread: stop */

        int tid = ready[0];
        ready_remove(tid);

        cur = tid;
        T[tid].fn(T[tid].arg);              /* one step */
        cur = K_TID_NONE;

        /*
         * A normal return or k_yield() leaves the thread READY and puts it
         * to the back. ready_add() is a no-op when k_yield() already did it,
         * and BLOCKED/EXITED threads are not re-queued.
         */
        if (T[tid].state == K_READY) ready_add(tid);
        done++;
    }
    return done;
}

void k_yield(void)
{
    if (!in_step()) return;
    ready_add(cur);
}

void k_exit(void)
{
    struct k_thread *me;

    if (!in_step()) return;

    me = &T[cur];
    me->state = K_EXITED;
    ready_remove(cur);

    /* Section 3: wake every joining thread, in join-enqueue FIFO order. */
    for (int i = 0; i < me->njoiners; i++) {
        int j = me->joiners[i];
        T[j].join_target = -1;
        T[j].state = K_READY;
        ready_add(j);
    }
    me->njoiners = 0;
}

int k_join(int tid)
{
    struct k_thread *tgt;

    if (!in_step()) return -K_EINVAL;                              /* section 14 */
    if (tid < 0 || tid >= K_MAX_THREADS || T[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (tid == cur) return -K_EINVAL;
    if (T[tid].state == K_EXITED) return 0;

    tgt = &T[tid];
    {
        int already = 0;
        for (int i = 0; i < tgt->njoiners; i++) {
            if (tgt->joiners[i] == cur) { already = 1; break; }
        }
        if (!already) tgt->joiners[tgt->njoiners++] = cur;
    }
    T[cur].join_target = tid;
    T[cur].state = K_BLOCKED;
    ready_remove(cur);
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* Locks                                                              */
/* ------------------------------------------------------------------ */

int k_lock_create(void)
{
    for (int h = 0; h < K_MAX_LOCKS; h++) {
        if (!L[h].in_use) {
            L[h].in_use = 1;
            L[h].owner = K_TID_NONE;
            L[h].n = 0;
            return h;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    struct k_lock *lk;

    if (!in_step() || !lock_valid(lock)) return -K_EINVAL;

    lk = &L[lock];
    if (lk->owner == K_TID_NONE) {         /* free: take it now */
        lk->owner = cur;
        return 0;
    }
    if (lk->owner == cur) return 0;        /* retry after handoff, or owner */

    if (!lock_q_contains(lock, cur))       /* no duplicate enqueue */
        lk->q[lk->n++] = cur;
    T[cur].state = K_BLOCKED;
    ready_remove(cur);
    return K_PENDING;
}

int k_lock_release(int lock)
{
    struct k_lock *lk;

    if (!in_step()) return -K_EINVAL;
    if (!lock_valid(lock)) return -K_EINVAL;

    lk = &L[lock];
    if (lk->owner != cur) return -K_EPERM;

    lk->owner = K_TID_NONE;
    lock_handoff(lock);                    /* direct handoff to queue head */
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock)) return -K_EINVAL;
    if (L[lock].owner != K_TID_NONE || L[lock].n > 0)
        return -K_EBUSY;
    L[lock].in_use = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock)) return K_TID_NONE;
    return L[lock].owner;
}

/* ------------------------------------------------------------------ */
/* Condition variables                                                */
/* ------------------------------------------------------------------ */

int k_cond_create(void)
{
    for (int h = 0; h < K_MAX_CONDS; h++) {
        if (!C[h].in_use) {
            C[h].in_use = 1;
            C[h].n = 0;
            return h;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    struct k_thread *me;
    struct k_lock *lk;

    if (!in_step()) return -K_EINVAL;
    if (!cond_valid(cond) || !lock_valid(lock)) return -K_EINVAL;

    me = &T[cur];
    lk = &L[lock];
    if (lk->owner != cur) return -K_EINVAL;   /* must hold the lock */

    /* Retry after signal/broadcast: the lock is owned again, complete. */
    if (me->wait_cond != -1) {
        me->wait_cond = -1;
        me->wait_lock = -1;
        return 0;
    }

    /* First wait: join the condition's FIFO queue. */
    C[cond].q[C[cond].n++] = cur;
    me->wait_cond = cond;
    me->wait_lock = lock;

    /* Release the lock per section 5.3 (may hand it to a lock waiter). */
    lk->owner = K_TID_NONE;
    lock_handoff(lock);

    me->state = K_BLOCKED;
    ready_remove(cur);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    struct k_cond *cv;
    struct k_lock *lk;
    int w;
    int lh;

    if (!cond_valid(cond)) return -K_EINVAL;

    cv = &C[cond];
    if (cv->n == 0) return 0;                /* no waiter: remembered nothing */

    /* Longest-waiting waiter leaves the condition queue. */
    w = cv->q[0];
    for (int i = 1; i < cv->n; i++) cv->q[i - 1] = cv->q[i];
    cv->n--;

    /* It goes to the FRONT of its lock's queue. */
    lh = T[w].wait_lock;
    lk = &L[lh];
    for (int i = lk->n; i > 0; i--) lk->q[i] = lk->q[i - 1];
    lk->q[0] = w;
    lk->n++;

    /* Free lock: it acquires immediately and becomes READY. */
    if (lk->owner == K_TID_NONE) lock_handoff(lh);
    return 0;
}

int k_cond_broadcast(int cond)
{
    struct k_cond *cv;
    int ws[K_MAX_THREADS];
    int k;
    int done_lock[K_MAX_LOCKS];
    int touched[K_MAX_LOCKS];
    int nt;

    if (!cond_valid(cond)) return -K_EINVAL;

    cv = &C[cond];
    if (cv->n == 0) return 0;

    /* Snapshot all waiters in FIFO order and empty the condition queue. */
    k = cv->n;
    for (int i = 0; i < k; i++) ws[i] = cv->q[i];
    cv->n = 0;

    memset(done_lock, 0, sizeof(done_lock));
    nt = 0;

    /*
     * Move every waiter to its lock's queue front. Waiters sharing a lock
     * are moved as one FIFO-ordered block so their relative order survives.
     */
    for (int i = 0; i < k; i++) {
        int lh = T[ws[i]].wait_lock;
        struct k_lock *lk;
        int grp[K_MAX_THREADS];
        int gn = 0;

        if (done_lock[lh]) continue;
        done_lock[lh] = 1;

        for (int m = 0; m < k; m++) {
            if (T[ws[m]].wait_lock == lh) grp[gn++] = ws[m];
        }

        lk = &L[lh];
        for (int m = lk->n - 1; m >= 0; m--) lk->q[m + gn] = lk->q[m];
        for (int m = 0; m < gn; m++) lk->q[m] = grp[m];
        lk->n += gn;

        touched[nt++] = lh;
    }

    /* For each now-free lock only its new queue head acquires it. */
    for (int i = 0; i < nt; i++) {
        int lh = touched[i];
        if (L[lh].owner == K_TID_NONE) lock_handoff(lh);
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond)) return -K_EINVAL;
    if (C[cond].n > 0) return -K_EBUSY;
    C[cond].in_use = 0;
    return 0;
}
