#include "kernel.h"

/*
 * Deterministic cooperative kernel.
 *
 * All bookkeeping lives in the fixed-size static tables below. There is no
 * allocator, no real thread, no signal and no atomic operation: one call to
 * k_run() step invokes one READY thread function on the caller's stack.
 */

#define WAIT_NONE 0
#define WAIT_LOCK 1
#define WAIT_COND 2
#define WAIT_JOIN 3

typedef struct {
    k_thread_fn fn;
    void       *arg;
    int         state;       /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    int         wait_kind;   /* WAIT_* */
    int         join_target; /* tid waited on by WAIT_JOIN */
    int         join_done;   /* a joined target exited while we were blocked */
    int         cw_pending;  /* cond_wait resume marker */
    int         cw_cond;     /* cond handle of the suspended cond_wait */
    int         cw_lock;     /* lock handle of the suspended cond_wait */
} k_thread;

typedef struct {
    int used;
    int owner;                  /* tid, or K_TID_NONE */
    int q[K_MAX_THREADS];       /* FIFO of tids waiting on the lock */
    int qn;
} k_lock_obj;

typedef struct {
    int used;
    int q[K_MAX_THREADS];       /* FIFO of tids waiting on the cond */
    int qn;
} k_cond_obj;

static k_thread   k_threads[K_MAX_THREADS];
static k_lock_obj k_locks[K_MAX_LOCKS];
static k_cond_obj k_conds[K_MAX_CONDS];

/* FIFO ready queue: holds tids in K_READY state awaiting a step. */
static int k_ready[K_MAX_THREADS];
static int k_ready_n;
static int running_tid;        /* tid currently being invoked, K_TID_NONE otherwise */

/* ---- ready queue ------------------------------------------------------- */

static void ready_push(int tid) {
    k_ready[k_ready_n++] = tid;
}

static int ready_pop(void) {
    int tid = k_ready[0];
    for (int i = 1; i < k_ready_n; i++) {
        k_ready[i - 1] = k_ready[i];
    }
    k_ready_n--;
    return tid;
}

static void wake_thread(int tid) {
    k_threads[tid].state = K_READY;
    k_threads[tid].wait_kind = WAIT_NONE;
    ready_push(tid);
}

/* ---- lock internals ---------------------------------------------------- */

static int lock_valid(int lock) {
    return lock >= 0 && lock < K_MAX_LOCKS && k_locks[lock].used;
}

/* Release a lock known to be held; hand ownership to the head waiter. */
static void lock_handoff(int lock) {
    k_lock_obj *l = &k_locks[lock];
    if (l->qn > 0) {
        int tid = l->q[0];
        for (int i = 1; i < l->qn; i++) {
            l->q[i - 1] = l->q[i];
        }
        l->qn--;
        l->owner = tid;
        /* The cond_wait resume marker (if any) is deliberately preserved. */
        wake_thread(tid);
    } else {
        l->owner = K_TID_NONE;
    }
}

/* Move a signalled cond waiter onto the front of its lock's queue. */
static void cond_wake_one(int tid) {
    k_thread *t = &k_threads[tid];
    int lock = t->cw_lock;

    if (lock_valid(lock)) {
        k_lock_obj *l = &k_locks[lock];
        for (int i = l->qn; i > 0; i--) {
            l->q[i] = l->q[i - 1];
        }
        l->q[0] = tid;
        l->qn++;
        t->state = K_BLOCKED;
        t->wait_kind = WAIT_LOCK;
    } else {
        /* The lock vanished while we slept: the retried k_cond_wait()
         * will report -K_EINVAL. */
        t->cw_pending = 0;
        wake_thread(tid);
    }
}

/* ---- lifecycle --------------------------------------------------------- */

void k_init(void) {
    for (int i = 0; i < K_MAX_THREADS; i++) {
        k_threads[i].fn = NULL;
        k_threads[i].arg = NULL;
        k_threads[i].state = K_UNUSED;
        k_threads[i].wait_kind = WAIT_NONE;
        k_threads[i].join_target = K_TID_NONE;
        k_threads[i].join_done = 0;
        k_threads[i].cw_pending = 0;
        k_threads[i].cw_cond = K_HANDLE_NONE;
        k_threads[i].cw_lock = K_HANDLE_NONE;
    }
    for (int i = 0; i < K_MAX_LOCKS; i++) {
        k_locks[i].used = 0;
        k_locks[i].owner = K_TID_NONE;
        k_locks[i].qn = 0;
    }
    for (int i = 0; i < K_MAX_CONDS; i++) {
        k_conds[i].used = 0;
        k_conds[i].qn = 0;
    }
    k_ready_n = 0;
    running_tid = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg) {
    if (fn == NULL) {
        return K_TID_NONE;
    }
    /* Lowest free tid first; exited slots are reusable. */
    for (int tid = 0; tid < K_MAX_THREADS; tid++) {
        if (k_threads[tid].state == K_UNUSED ||
            k_threads[tid].state == K_EXITED) {
            k_thread *t = &k_threads[tid];
            t->fn = fn;
            t->arg = arg;
            t->state = K_READY;
            t->wait_kind = WAIT_NONE;
            t->join_target = K_TID_NONE;
            t->join_done = 0;
            t->cw_pending = 0;
            t->cw_cond = K_HANDLE_NONE;
            t->cw_lock = K_HANDLE_NONE;
            ready_push(tid);
            return tid;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS) {
        return K_UNUSED;
    }
    return k_threads[tid].state;
}

int k_current(void) {
    return running_tid;
}

int k_run(int max_steps) {
    if (max_steps < 0) {
        return -1;
    }
    int done = 0;
    while (done < max_steps && k_ready_n > 0) {
        int tid = ready_pop();
        running_tid = tid;
        k_threads[tid].fn(k_threads[tid].arg);
        running_tid = K_TID_NONE;
        /* A plain return (or k_yield) leaves the thread READY: requeue it
         * at the back. Blocked and exited threads stay out of the queue. */
        if (k_threads[tid].state == K_READY) {
            ready_push(tid);
        }
        done++;
    }
    return done;
}

void k_yield(void) {
    /* Returning from the step function already moves the caller to the
     * back of the READY queue, so there is nothing else to do. */
}

void k_exit(void) {
    if (running_tid == K_TID_NONE) {
        return;
    }
    int self = running_tid;

    /* Release every lock still held by the exiting thread, handing
     * ownership on to queued waiters. */
    for (int l = 0; l < K_MAX_LOCKS; l++) {
        if (k_locks[l].used && k_locks[l].owner == self) {
            lock_handoff(l);
        }
    }

    /* Wake every thread blocked joining this one. */
    for (int tid = 0; tid < K_MAX_THREADS; tid++) {
        k_thread *t = &k_threads[tid];
        if (t->state == K_BLOCKED &&
            t->wait_kind == WAIT_JOIN &&
            t->join_target == self) {
            t->join_done = 1;
            wake_thread(tid);
        }
    }

    k_threads[self].state = K_EXITED;
    k_threads[self].wait_kind = WAIT_NONE;
    k_threads[self].cw_pending = 0;
}

int k_join(int tid) {
    if (running_tid == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (tid < 0 || tid >= K_MAX_THREADS ||
        k_threads[tid].state == K_UNUSED) {
        return -K_EINVAL;
    }
    if (tid == running_tid) {
        return -K_EINVAL;
    }
    k_thread *self = &k_threads[running_tid];
    if (self->join_done) {
        self->join_done = 0;
        return 0;
    }
    if (k_threads[tid].state == K_EXITED) {
        return 0;
    }
    self->state = K_BLOCKED;
    self->wait_kind = WAIT_JOIN;
    self->join_target = tid;
    return K_PENDING;
}

/* ---- locks ------------------------------------------------------------- */

int k_lock_create(void) {
    for (int lock = 0; lock < K_MAX_LOCKS; lock++) {
        if (!k_locks[lock].used) {
            k_locks[lock].used = 1;
            k_locks[lock].owner = K_TID_NONE;
            k_locks[lock].qn = 0;
            return lock;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    if (running_tid == K_TID_NONE || !lock_valid(lock)) {
        return -K_EINVAL;
    }
    k_lock_obj *l = &k_locks[lock];
    if (l->owner == running_tid) {
        return 0;
    }
    if (l->owner == K_TID_NONE) {
        l->owner = running_tid;
        return 0;
    }
    l->q[l->qn++] = running_tid;
    k_threads[running_tid].state = K_BLOCKED;
    k_threads[running_tid].wait_kind = WAIT_LOCK;
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (running_tid == K_TID_NONE || !lock_valid(lock)) {
        return -K_EINVAL;
    }
    k_lock_obj *l = &k_locks[lock];
    if (l->owner != running_tid) {
        return -K_EPERM;
    }
    lock_handoff(lock);
    return 0;
}

int k_lock_destroy(int lock) {
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    k_lock_obj *l = &k_locks[lock];
    if (l->owner != K_TID_NONE || l->qn > 0) {
        return -K_EBUSY;
    }
    l->used = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_valid(lock)) {
        return K_TID_NONE;
    }
    return k_locks[lock].owner;
}

/* ---- condition variables ----------------------------------------------- */

int k_cond_create(void) {
    for (int cond = 0; cond < K_MAX_CONDS; cond++) {
        if (!k_conds[cond].used) {
            k_conds[cond].used = 1;
            k_conds[cond].qn = 0;
            return cond;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    if (running_tid == K_TID_NONE) {
        return -K_EINVAL;
    }
    if (cond < 0 || cond >= K_MAX_CONDS || !k_conds[cond].used) {
        return -K_EINVAL;
    }
    if (!lock_valid(lock)) {
        return -K_EINVAL;
    }
    k_thread *self = &k_threads[running_tid];

    /* Retry after a signal/broadcast handed the lock back to us. */
    if (self->cw_pending &&
        self->cw_cond == cond &&
        self->cw_lock == lock &&
        k_locks[lock].owner == running_tid) {
        self->cw_pending = 0;
        return 0;
    }

    if (k_locks[lock].owner != running_tid) {
        return -K_EINVAL;
    }

    /* Release the lock (with direct handoff to any lock waiter). */
    lock_handoff(lock);

    /* Block on the condition. */
    k_conds[cond].q[k_conds[cond].qn++] = running_tid;
    self->state = K_BLOCKED;
    self->wait_kind = WAIT_COND;
    self->cw_pending = 1;
    self->cw_cond = cond;
    self->cw_lock = lock;
    return K_PENDING;
}

int k_cond_signal(int cond) {
    if (cond < 0 || cond >= K_MAX_CONDS || !k_conds[cond].used) {
        return 0;
    }
    k_cond_obj *c = &k_conds[cond];
    if (c->qn == 0) {
        return 0;
    }
    int tid = c->q[0];
    for (int i = 1; i < c->qn; i++) {
        c->q[i - 1] = c->q[i];
    }
    c->qn--;
    cond_wake_one(tid);
    return 0;
}

int k_cond_broadcast(int cond) {
    if (cond < 0 || cond >= K_MAX_CONDS || !k_conds[cond].used) {
        return 0;
    }
    k_cond_obj *c = &k_conds[cond];
    /* Walk the FIFO backwards so push-front onto each lock queue keeps
     * the original waiter ordering at the front. */
    for (int i = c->qn - 1; i >= 0; i--) {
        cond_wake_one(c->q[i]);
    }
    c->qn = 0;
    return 0;
}

int k_cond_destroy(int cond) {
    if (cond < 0 || cond >= K_MAX_CONDS || !k_conds[cond].used) {
        return -K_EINVAL;
    }
    if (k_conds[cond].qn > 0) {
        return -K_EBUSY;
    }
    k_conds[cond].used = 0;
    return 0;
}
