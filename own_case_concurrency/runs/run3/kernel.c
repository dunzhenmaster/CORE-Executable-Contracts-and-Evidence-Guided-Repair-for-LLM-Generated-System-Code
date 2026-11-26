/*
 * Deterministic cooperative kernel.
 *
 * No real concurrency: k_run() executes scheduling steps, and one step invokes
 * one READY thread function once.  All bookkeeping lives in the fixed tables
 * below (one queue link per thread is enough, because a thread is blocked on at
 * most one object at a time).
 *
 * Blocking protocol: a blocking call that cannot complete yet marks the caller
 * BLOCKED, records what it is waiting for, and returns K_PENDING; the caller's
 * function returns, and the kernel re-invokes it later.  On the re-entry the
 * same call inspects the recorded wait and either completes (0) or blocks again
 * (K_PENDING).  A lock handed off by k_lock_release()/k_cond_* is therefore
 * already owned by the waiter when its function runs again.
 */

#include "kernel.h"

/* What a blocked thread is waiting for. */
#define W_NONE 0
#define W_LOCK 1
#define W_COND 2
#define W_JOIN 3

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;              /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED   */
    int queued;             /* placed in the ready set (not running)       */
    long long age;          /* ready age: smaller == has waited longer     */
    int q_next;             /* link while queued on a lock or condition    */
    int wait_kind;          /* W_*                                         */
    int wait_lock;          /* lock this thread waits for (W_LOCK/W_COND)  */
    int wait_cond;          /* condition this thread waits on (W_COND)     */
    int wait_tid;           /* target of K_join (W_JOIN)                   */
    int granted;            /* lock has already been handed to this waiter */
} thread_slot;

typedef struct {
    int used;
    int owner;              /* tid, or K_TID_NONE */
    int head, tail;         /* FIFO queue of waiters */
    int count;
} lock_slot;

typedef struct {
    int used;
    int head, tail;         /* FIFO queue of waiters */
    int count;
} cond_slot;

static thread_slot g_threads[K_MAX_THREADS];
static lock_slot g_locks[K_MAX_LOCKS];
static cond_slot g_conds[K_MAX_CONDS];

static int g_cur;               /* thread being invoked, or K_TID_NONE */
static long long g_clock;       /* monotonic "became ready" stamp      */

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static int tid_valid(int tid) {
    return tid >= 0 && tid < K_MAX_THREADS;
}

static void pending_clear(int tid) {
    g_threads[tid].wait_kind = W_NONE;
    g_threads[tid].wait_lock = K_HANDLE_NONE;
    g_threads[tid].wait_cond = K_HANDLE_NONE;
    g_threads[tid].wait_tid = K_TID_NONE;
    g_threads[tid].granted = 0;
}

/* FIFO queue whose links are kept in the thread table. */
static void q_push(int *head, int *tail, int *count, int tid) {
    g_threads[tid].q_next = K_TID_NONE;
    if (*tail == K_TID_NONE)
        *head = tid;
    else
        g_threads[*tail].q_next = tid;
    *tail = tid;
    (*count)++;
}

static int q_pop(int *head, int *tail, int *count) {
    int t = *head;
    if (t == K_TID_NONE)
        return K_TID_NONE;
    *head = g_threads[t].q_next;
    if (*head == K_TID_NONE)
        *tail = K_TID_NONE;
    g_threads[t].q_next = K_TID_NONE;
    (*count)--;
    return t;
}

/* Put a thread at the head of a queue (used for condition wakeups). */
static void q_push_front(int *head, int *tail, int *count, int tid) {
    if (g_threads[tid].q_next != K_TID_NONE || *head == tid) {
        /* defensive: never link a thread twice */
        return;
    }
    g_threads[tid].q_next = *head;
    *head = tid;
    if (*tail == K_TID_NONE)
        *tail = tid;
    (*count)++;
}

/* Unlink a thread from a FIFO queue (used when a thread exits while it is
 * still queued for a lock as the completion of a condition wait). */
static void q_remove(int *head, int *tail, int *count, int tid) {
    int prev = K_TID_NONE;
    int t;
    for (t = *head; t != K_TID_NONE; t = g_threads[t].q_next) {
        if (t == tid) {
            if (prev == K_TID_NONE)
                *head = g_threads[t].q_next;
            else
                g_threads[prev].q_next = g_threads[t].q_next;
            if (*tail == t)
                *tail = prev;
            g_threads[t].q_next = K_TID_NONE;
            (*count)--;
            return;
        }
        prev = t;
    }
}

/* Make a thread READY with the given age.  A thread that is already waiting
 * its turn in the ready set keeps its place (it must not be pushed back by a
 * later event, e.g. an object handed to it after it was already unblocked). */
static void make_ready(int tid, long long age) {
    thread_slot *t;
    if (!tid_valid(tid))
        return;
    t = &g_threads[tid];
    if (t->state == K_UNUSED || t->state == K_EXITED)
        return;
    if (t->state == K_READY && t->queued)
        return;
    t->state = K_READY;
    t->queued = 1;
    t->age = age;
}

/* A fresh make-ready event: goes behind everything already waiting. */
static void make_ready_new(int tid) {
    g_clock++;
    make_ready(tid, g_clock);
}

/* Oldest READY thread wins; equal ages are broken by the lower tid. */
static int pick_ready(void) {
    int best = K_TID_NONE;
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (!g_threads[i].queued)
            continue;
        if (best == K_TID_NONE) {
            best = i;
            continue;
        }
        if (g_threads[i].age < g_threads[best].age) {
            best = i;
        } else if (g_threads[i].age == g_threads[best].age && i < best) {
            best = i;
        }
    }
    return best;
}

/* Hand ownership of `lock` to its longest-waiting waiter, if any. */
static void lock_handoff(int lock) {
    lock_slot *l = &g_locks[lock];
    int w = q_pop(&l->head, &l->tail, &l->count);
    if (w == K_TID_NONE) {
        l->owner = K_TID_NONE;
        return;
    }
    l->owner = w;
    g_threads[w].granted = 1;
    make_ready_new(w);
}

/* ------------------------------------------------------------------ */
/* kernel                                                              */
/* ------------------------------------------------------------------ */

void k_init(void) {
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        thread_slot *t = &g_threads[i];
        t->fn = NULL;
        t->arg = NULL;
        t->state = K_UNUSED;
        t->queued = 0;
        t->age = 0;
        t->q_next = K_TID_NONE;
        t->wait_kind = W_NONE;
        t->wait_lock = K_HANDLE_NONE;
        t->wait_cond = K_HANDLE_NONE;
        t->wait_tid = K_TID_NONE;
        t->granted = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].head = g_locks[i].tail = K_TID_NONE;
        g_locks[i].count = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].head = g_conds[i].tail = K_TID_NONE;
        g_conds[i].count = 0;
    }
    g_cur = K_TID_NONE;
    g_clock = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int i;
    if (fn == NULL)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        thread_slot *t = &g_threads[i];
        if (t->state == K_UNUSED || t->state == K_EXITED) {
            t->fn = fn;
            t->arg = arg;
            t->queued = 0;
            t->q_next = K_TID_NONE;
            pending_clear(i);
            g_clock++;
            t->state = K_READY;
            t->queued = 1;
            t->age = g_clock;
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (!tid_valid(tid))
        return K_UNUSED;
    return g_threads[tid].state;
}

int k_current(void) {
    return g_cur;
}

int k_run(int max_steps) {
    int done = 0;
    if (max_steps < 0)
        return -1;
    while (done < max_steps) {
        int t = pick_ready();
        if (t == K_TID_NONE)
            break;
        g_threads[t].queued = 0;
        g_cur = t;
        g_threads[t].fn(g_threads[t].arg);
        g_cur = K_TID_NONE;
        if (g_threads[t].state == K_READY) {
            /* returned or yielded: back of the ready queue */
            g_clock++;
            g_threads[t].age = g_clock;
            g_threads[t].queued = 1;
        }
        done++;
    }
    g_cur = K_TID_NONE;
    return done;
}

void k_yield(void) {
    /* The caller stays READY and is re-queued at the back when its step ends,
     * which is exactly what happens when the function simply returns. */
}

void k_exit(void) {
    int t = g_cur;
    int i;
    if (t == K_TID_NONE)
        return;
    /* If this thread is still queued for a lock (it was handed to it by a
     * condition signal but has not taken ownership yet), leave that queue:
     * a lock must never be handed to a thread that can no longer run. */
    if (!g_threads[t].granted && (g_threads[t].wait_kind == W_LOCK ||
                                  g_threads[t].wait_kind == W_COND)) {
        int lk = g_threads[t].wait_lock;
        if (lk >= 0 && lk < K_MAX_LOCKS && g_locks[lk].used)
            q_remove(&g_locks[lk].head, &g_locks[lk].tail, &g_locks[lk].count, t);
    }
    g_threads[t].state = K_EXITED;
    g_threads[t].queued = 0;
    pending_clear(t);
    g_threads[t].arg = NULL;
    /* wake every thread blocked joining the caller */
    for (i = 0; i < K_MAX_THREADS; i++) {
        thread_slot *j = &g_threads[i];
        if (j->state == K_BLOCKED && j->wait_kind == W_JOIN && j->wait_tid == t) {
            j->wait_kind = W_NONE;
            j->wait_tid = K_TID_NONE;
            make_ready_new(i);
        }
    }
}

int k_join(int tid) {
    if (!tid_valid(tid) || g_threads[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (tid == g_cur)
        return -K_EINVAL;
    if (g_threads[tid].state == K_EXITED)
        return 0;
    if (g_cur == K_TID_NONE)
        return -K_EINVAL;
    g_threads[g_cur].wait_kind = W_JOIN;
    g_threads[g_cur].wait_tid = tid;
    g_threads[g_cur].wait_lock = K_HANDLE_NONE;
    g_threads[g_cur].wait_cond = K_HANDLE_NONE;
    g_threads[g_cur].granted = 0;
    g_threads[g_cur].state = K_BLOCKED;
    g_threads[g_cur].queued = 0;
    return K_PENDING;
}

/* ------------------------------------------------------------------ */
/* locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void) {
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].head = g_locks[i].tail = K_TID_NONE;
            g_locks[i].count = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    thread_slot *me;
    lock_slot *l;

    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return -K_EINVAL;
    if (g_cur == K_TID_NONE)
        return -K_EINVAL;
    me = &g_threads[g_cur];
    l = &g_locks[lock];

    /* re-entry of an acquire that blocked earlier */
    if (me->wait_kind == W_LOCK && me->wait_lock == lock) {
        if (me->granted) {
            pending_clear(g_cur);   /* ownership was handed to us already */
            return 0;
        }
        return K_PENDING;           /* still queued for it */
    }
    /* Already the owner.  A lock handed over as the completion of a condition
     * wait is also owned here; the record of that pending wait is deliberately
     * kept, because the function that re-runs may re-issue the wait first (or
     * simply proceed and release the lock, which clears the record). */
    if (l->owner == g_cur)
        return 0;
    if (l->owner == K_TID_NONE) {
        l->owner = g_cur;
        return 0;
    }
    /* Was this thread already placed in this lock's queue by a condition
     * signal?  Then keep its queue position (and the condition wait it is
     * completing) instead of queueing a second time. */
    if (me->wait_kind == W_COND && me->wait_lock == lock) {
        me->state = K_BLOCKED;
        me->queued = 0;
        return K_PENDING;
    }
    /* block behind the current waiters */
    me->wait_kind = W_LOCK;
    me->wait_lock = lock;
    me->wait_cond = K_HANDLE_NONE;
    me->wait_tid = K_TID_NONE;
    me->granted = 0;
    me->state = K_BLOCKED;
    me->queued = 0;
    q_push(&l->head, &l->tail, &l->count, g_cur);
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return -K_EINVAL;
    if (g_cur == K_TID_NONE || g_locks[lock].owner != g_cur)
        return -K_EPERM;
    /* holding the lock consumes any pending acquire/wait of the caller */
    pending_clear(g_cur);
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return -K_EINVAL;
    if (g_locks[lock].owner != K_TID_NONE || g_locks[lock].count > 0)
        return -K_EBUSY;
    g_locks[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return K_TID_NONE;
    return g_locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void) {
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].head = g_conds[i].tail = K_TID_NONE;
            g_conds[i].count = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    thread_slot *me;
    lock_slot *l;

    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !g_locks[lock].used)
        return -K_EINVAL;
    if (g_cur == K_TID_NONE)
        return -K_EINVAL;
    me = &g_threads[g_cur];
    l = &g_locks[lock];

    /* re-entry of a wait that blocked earlier */
    if (me->wait_kind == W_COND && me->wait_cond == cond && me->wait_lock == lock) {
        if (me->granted) {
            pending_clear(g_cur);   /* lock handed back to us: the wait is over */
            return 0;
        }
        /* signalled, but the lock has not been released yet: keep waiting for
         * it; we are already queued on the lock. */
        me->state = K_BLOCKED;
        me->queued = 0;
        return K_PENDING;
    }
    if (l->owner != g_cur)
        return -K_EINVAL;

    /* release the lock (handing it on) and wait on the condition */
    lock_handoff(lock);
    me->wait_kind = W_COND;
    me->wait_cond = cond;
    me->wait_lock = lock;
    me->wait_tid = K_TID_NONE;
    me->granted = 0;
    me->state = K_BLOCKED;
    me->queued = 0;
    q_push(&g_conds[cond].head, &g_conds[cond].tail, &g_conds[cond].count, g_cur);
    return K_PENDING;
}

int k_cond_signal(int cond) {
    int w, lock;
    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used)
        return 0;
    w = q_pop(&g_conds[cond].head, &g_conds[cond].tail, &g_conds[cond].count);
    if (w == K_TID_NONE)
        return 0;
    lock = g_threads[w].wait_lock;
    if (!(lock >= 0 && lock < K_MAX_LOCKS && g_locks[lock].used)) {
        /* inconsistent bookkeeping: nothing sensible to do */
        return 0;
    }
    /* to the front of the lock's queue: it gets the lock on the next release */
    q_push_front(&g_locks[lock].head, &g_locks[lock].tail, &g_locks[lock].count, w);
    make_ready_new(w);
    /* If nobody holds the lock there is nothing to wait for: hand it over now
     * (the documented case has the signaller holding the lock). */
    if (g_locks[lock].owner == K_TID_NONE)
        lock_handoff(lock);
    return 0;
}

int k_cond_broadcast(int cond) {
    int order[K_MAX_THREADS];
    int old_head[K_MAX_LOCKS];
    int last[K_MAX_LOCKS];
    int touched[K_MAX_LOCKS];
    int n = 0, i, t;

    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used)
        return 0;

    /* detach every waiter, in FIFO order */
    for (t = g_conds[cond].head; t != K_TID_NONE; t = g_threads[t].q_next) {
        if (n < K_MAX_THREADS)
            order[n++] = t;
    }
    g_conds[cond].head = g_conds[cond].tail = K_TID_NONE;
    g_conds[cond].count = 0;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        touched[i] = 0;
        old_head[i] = K_TID_NONE;
        last[i] = K_TID_NONE;
    }

    /* Put them at the front of their locks' queues, keeping their FIFO order. */
    for (i = 0; i < n; i++) {
        int w = order[i];
        int lock = g_threads[w].wait_lock;
        if (!(lock >= 0 && lock < K_MAX_LOCKS && g_locks[lock].used))
            continue;
        if (!touched[lock]) {
            touched[lock] = 1;
            old_head[lock] = g_locks[lock].head;
            last[lock] = w;
            g_locks[lock].head = w;
            g_threads[w].q_next = K_TID_NONE;
        } else {
            g_threads[last[lock]].q_next = w;
            last[lock] = w;
            g_threads[w].q_next = K_TID_NONE;
        }
        g_locks[lock].count++;
        make_ready(w, g_clock + 1);
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!touched[i])
            continue;
        g_threads[last[i]].q_next = old_head[i];
        if (old_head[i] == K_TID_NONE)
            g_locks[i].tail = last[i];
    }
    if (n > 0)
        g_clock++;
    /* An unowned lock has nothing to be released: hand it over right away. */
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (touched[i] && g_locks[i].owner == K_TID_NONE)
            lock_handoff(i);
    }
    return 0;
}

int k_cond_destroy(int cond) {
    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used)
        return -K_EINVAL;
    if (g_conds[cond].count > 0)
        return -K_EBUSY;
    g_conds[cond].used = 0;
    return 0;
}
