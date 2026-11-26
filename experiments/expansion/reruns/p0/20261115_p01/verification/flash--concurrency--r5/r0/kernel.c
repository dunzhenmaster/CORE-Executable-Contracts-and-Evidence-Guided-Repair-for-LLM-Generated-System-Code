/* Deterministic cooperative kernel: see kernel.h for the model. */

#include "kernel.h"

#define PEND_NONE      0
#define PEND_ACQUIRE   1
#define PEND_COND      2
#define PEND_JOIN      3
#define PEND_JOIN_DONE 4

#define QK_NONE 0
#define QK_LOCK 1
#define QK_COND 2

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
    unsigned long ready_seq;   /* smaller == has been READY longer */
    int pend;                  /* pending blocking operation */
    int pend_obj;              /* lock/cond handle, or join target tid */
    int pend_lock;             /* lock associated with a cond wait */
    int qkind;                 /* queue this thread currently sits in */
    int qobj;                  /* handle of that queue */
    int qnext;                 /* next tid in that queue */
} thread_slot;

typedef struct {
    int used;
    int owner;
    int qhead;
    int qtail;
} lock_slot;

typedef struct {
    int used;
    int qhead;
    int qtail;
} cond_slot;

static thread_slot g_threads[K_MAX_THREADS];
static lock_slot g_locks[K_MAX_LOCKS];
static cond_slot g_conds[K_MAX_CONDS];
static int g_current = K_TID_NONE;
static unsigned long g_seq;

static int valid_lock(int lock)
{
    return lock >= 0 && lock < K_MAX_LOCKS && g_locks[lock].used;
}

static int valid_cond(int cond)
{
    return cond >= 0 && cond < K_MAX_CONDS && g_conds[cond].used;
}

/* ---- FIFO queues (a thread is in at most one queue) -------------------- */

static void lq_push_back(int lock, int tid)
{
    lock_slot *lk = &g_locks[lock];
    thread_slot *th = &g_threads[tid];

    th->qnext = K_TID_NONE;
    if (lk->qtail < 0) {
        lk->qhead = tid;
    } else {
        g_threads[lk->qtail].qnext = tid;
    }
    lk->qtail = tid;
    th->qkind = QK_LOCK;
    th->qobj = lock;
}

/* Insert a signalled condition waiter into a lock queue: after any waiters that
 * earlier signals/broadcasts already moved there (so condition waiters keep
 * their condition FIFO order) but ahead of plain lock acquirers. */
static void lq_push_cond(int lock, int tid)
{
    lock_slot *lk = &g_locks[lock];
    thread_slot *th = &g_threads[tid];
    int last = K_TID_NONE;
    int cur = lk->qhead;

    while (cur >= 0 && g_threads[cur].pend == PEND_COND) {
        last = cur;
        cur = g_threads[cur].qnext;
    }
    th->qnext = (last < 0) ? lk->qhead : g_threads[last].qnext;
    if (last < 0) {
        lk->qhead = tid;
        if (lk->qtail < 0) {
            lk->qtail = tid;
        }
    } else {
        g_threads[last].qnext = tid;
        if (lk->qtail == last) {
            lk->qtail = tid;
        }
    }
    th->qkind = QK_LOCK;
    th->qobj = lock;
}

static int lq_pop_front(int lock)
{
    lock_slot *lk = &g_locks[lock];
    int tid = lk->qhead;

    if (tid < 0) {
        return K_TID_NONE;
    }
    lk->qhead = g_threads[tid].qnext;
    if (lk->qhead < 0) {
        lk->qtail = K_TID_NONE;
    }
    g_threads[tid].qnext = K_TID_NONE;
    g_threads[tid].qkind = QK_NONE;
    g_threads[tid].qobj = K_HANDLE_NONE;
    return tid;
}

static void lq_remove(int lock, int tid)
{
    lock_slot *lk = &g_locks[lock];
    int prev = K_TID_NONE;
    int cur = lk->qhead;

    while (cur >= 0) {
        if (cur == tid) {
            int next = g_threads[cur].qnext;

            if (prev < 0) {
                lk->qhead = next;
            } else {
                g_threads[prev].qnext = next;
            }
            if (lk->qtail == cur) {
                lk->qtail = prev;
            }
            g_threads[cur].qnext = K_TID_NONE;
            g_threads[cur].qkind = QK_NONE;
            g_threads[cur].qobj = K_HANDLE_NONE;
            return;
        }
        prev = cur;
        cur = g_threads[cur].qnext;
    }
}

static void cq_push_back(int cond, int tid)
{
    cond_slot *cd = &g_conds[cond];
    thread_slot *th = &g_threads[tid];

    th->qnext = K_TID_NONE;
    if (cd->qtail < 0) {
        cd->qhead = tid;
    } else {
        g_threads[cd->qtail].qnext = tid;
    }
    cd->qtail = tid;
    th->qkind = QK_COND;
    th->qobj = cond;
}

static int cq_pop_front(int cond)
{
    cond_slot *cd = &g_conds[cond];
    int tid = cd->qhead;

    if (tid < 0) {
        return K_TID_NONE;
    }
    cd->qhead = g_threads[tid].qnext;
    if (cd->qhead < 0) {
        cd->qtail = K_TID_NONE;
    }
    g_threads[tid].qnext = K_TID_NONE;
    g_threads[tid].qkind = QK_NONE;
    g_threads[tid].qobj = K_HANDLE_NONE;
    return tid;
}

static void cq_remove(int cond, int tid)
{
    cond_slot *cd = &g_conds[cond];
    int prev = K_TID_NONE;
    int cur = cd->qhead;

    while (cur >= 0) {
        if (cur == tid) {
            int next = g_threads[cur].qnext;

            if (prev < 0) {
                cd->qhead = next;
            } else {
                g_threads[prev].qnext = next;
            }
            if (cd->qtail == cur) {
                cd->qtail = prev;
            }
            g_threads[cur].qnext = K_TID_NONE;
            g_threads[cur].qkind = QK_NONE;
            g_threads[cur].qobj = K_HANDLE_NONE;
            return;
        }
        prev = cur;
        cur = g_threads[cur].qnext;
    }
}

static void detach_thread(int tid)
{
    if (g_threads[tid].qkind == QK_LOCK) {
        lq_remove(g_threads[tid].qobj, tid);
    } else if (g_threads[tid].qkind == QK_COND) {
        cq_remove(g_threads[tid].qobj, tid);
    }
    g_threads[tid].qkind = QK_NONE;
    g_threads[tid].qobj = K_HANDLE_NONE;
    g_threads[tid].qnext = K_TID_NONE;
}

static void abandon_pending(int tid)
{
    thread_slot *th = &g_threads[tid];

    detach_thread(tid);
    th->pend = PEND_NONE;
    th->pend_obj = K_HANDLE_NONE;
    th->pend_lock = K_HANDLE_NONE;
}

static void wake_thread(int tid)
{
    g_threads[tid].state = K_READY;
    g_threads[tid].ready_seq = g_seq++;
}

static int pick_ready(void)
{
    int best = K_TID_NONE;
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state != K_READY) {
            continue;
        }
        if (best < 0) {
            best = i;
            continue;
        }
        if (g_threads[i].ready_seq < g_threads[best].ready_seq) {
            best = i;
        } else if (g_threads[i].ready_seq == g_threads[best].ready_seq &&
                   i < best) {
            best = i;
        }
    }
    return best;
}

/* Hand the lock to its longest-waiting queued thread, if any. */
static void release_lock(int lock)
{
    lock_slot *lk = &g_locks[lock];

    if (lk->qhead >= 0) {
        int next = lq_pop_front(lock);

        lk->owner = next;
        wake_thread(next);
    } else {
        lk->owner = K_TID_NONE;
    }
}

/* ---- public API -------------------------------------------------------- */

void k_init(void)
{
    int i;

    for (i = 0; i < K_MAX_THREADS; i++) {
        g_threads[i].state = K_UNUSED;
        g_threads[i].fn = NULL;
        g_threads[i].arg = NULL;
        g_threads[i].ready_seq = 0;
        g_threads[i].pend = PEND_NONE;
        g_threads[i].pend_obj = K_HANDLE_NONE;
        g_threads[i].pend_lock = K_HANDLE_NONE;
        g_threads[i].qkind = QK_NONE;
        g_threads[i].qobj = K_HANDLE_NONE;
        g_threads[i].qnext = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        g_locks[i].used = 0;
        g_locks[i].owner = K_TID_NONE;
        g_locks[i].qhead = K_TID_NONE;
        g_locks[i].qtail = K_TID_NONE;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        g_conds[i].used = 0;
        g_conds[i].qhead = K_TID_NONE;
        g_conds[i].qtail = K_TID_NONE;
    }
    g_current = K_TID_NONE;
    g_seq = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int slot = K_TID_NONE;
    int i;

    if (fn == NULL) {
        return K_TID_NONE;
    }
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_UNUSED ||
            g_threads[i].state == K_EXITED) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return K_TID_NONE;
    }
    detach_thread(slot);
    g_threads[slot].state = K_READY;
    g_threads[slot].fn = fn;
    g_threads[slot].arg = arg;
    g_threads[slot].ready_seq = g_seq++;
    g_threads[slot].pend = PEND_NONE;
    g_threads[slot].pend_obj = K_HANDLE_NONE;
    g_threads[slot].pend_lock = K_HANDLE_NONE;
    g_threads[slot].qkind = QK_NONE;
    g_threads[slot].qobj = K_HANDLE_NONE;
    g_threads[slot].qnext = K_TID_NONE;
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
    int steps = 0;

    if (max_steps < 0) {
        return -1;
    }
    if (g_current != K_TID_NONE) {
        return -1; /* not re-entrant */
    }
    while (steps < max_steps) {
        int tid = pick_ready();
        k_thread_fn fn;
        void *arg;

        if (tid < 0) {
            break;
        }
        g_current = tid;
        fn = g_threads[tid].fn;
        arg = g_threads[tid].arg;
        if (fn != NULL) {
            fn(arg);
        }
        g_current = K_TID_NONE;
        if (g_threads[tid].state == K_READY) {
            /* Returned from its function: back of the READY queue. */
            g_threads[tid].ready_seq = g_seq++;
        }
        steps++;
    }
    return steps;
}

void k_yield(void)
{
    if (g_current < 0) {
        return;
    }
    if (g_threads[g_current].state == K_READY) {
        g_threads[g_current].ready_seq = g_seq++;
    }
}

void k_exit(void)
{
    int me = g_current;
    int i;

    if (me < 0) {
        return;
    }
    detach_thread(me);
    g_threads[me].state = K_EXITED;
    g_threads[me].pend = PEND_NONE;
    g_threads[me].pend_obj = K_HANDLE_NONE;
    g_threads[me].pend_lock = K_HANDLE_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (g_threads[i].state == K_BLOCKED &&
            g_threads[i].pend == PEND_JOIN &&
            g_threads[i].pend_obj == me) {
            g_threads[i].pend = PEND_JOIN_DONE;
            wake_thread(i);
        }
    }
}

int k_join(int tid)
{
    int cur = g_current;
    thread_slot *me;

    if (cur < 0) {
        return -K_EINVAL;
    }
    if (tid < 0 || tid >= K_MAX_THREADS || tid == cur) {
        return -K_EINVAL;
    }
    me = &g_threads[cur];
    if (me->pend == PEND_JOIN_DONE && me->pend_obj == tid) {
        me->pend = PEND_NONE;
        return 0;
    }
    if (me->pend == PEND_JOIN && me->pend_obj == tid) {
        if (g_threads[tid].state == K_EXITED) {
            me->pend = PEND_NONE;
            return 0;
        }
        me->state = K_BLOCKED;
        return K_PENDING;
    }
    if (g_threads[tid].state == K_UNUSED) {
        return -K_EINVAL;
    }
    if (g_threads[tid].state == K_EXITED) {
        return 0;
    }
    abandon_pending(cur);
    me->pend = PEND_JOIN;
    me->pend_obj = tid;
    me->state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void)
{
    int i;

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!g_locks[i].used) {
            g_locks[i].used = 1;
            g_locks[i].owner = K_TID_NONE;
            g_locks[i].qhead = K_TID_NONE;
            g_locks[i].qtail = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int cur = g_current;
    thread_slot *me;
    lock_slot *lk;

    if (cur < 0 || !valid_lock(lock)) {
        return -K_EINVAL;
    }
    me = &g_threads[cur];
    lk = &g_locks[lock];

    if (me->pend == PEND_ACQUIRE && me->pend_obj == lock) {
        me->pend = PEND_NONE;
        if (lk->owner == cur) {
            return 0;
        }
        if (lk->owner == K_TID_NONE) {
            lq_remove(lock, cur);
            lk->owner = cur;
            return 0;
        }
        if (!(me->qkind == QK_LOCK && me->qobj == lock)) {
            lq_push_back(lock, cur);
        }
        me->state = K_BLOCKED;
        me->pend = PEND_ACQUIRE;
        me->pend_obj = lock;
        return K_PENDING;
    }

    /* Re-acquiring this lock while a signalled condition wait is pending is
     * the reacquisition step of that wait: keep the pending wait so that the
     * k_cond_wait() call that follows completes it (instead of releasing the
     * freshly acquired lock and waiting for a second signal). */
    if (me->pend == PEND_COND && me->pend_lock == lock) {
        if (lk->owner == cur) {
            return 0;
        }
        if (lk->owner == K_TID_NONE &&
            (lk->qhead == cur || lk->qhead < 0)) {
            lq_remove(lock, cur);
            lk->owner = cur;
            return 0;
        }
        /* Not at the head yet: stay in our (signalled-waiter) queue place. */
        if (!(me->qkind == QK_LOCK && me->qobj == lock)) {
            lq_push_cond(lock, cur);
        }
        me->state = K_BLOCKED;
        return K_PENDING;
    }
    /* The caller already owns the lock: the acquire succeeds as a no-op.
     * A thread that holds a lock across scheduling steps re-runs its
     * k_lock_acquire() call when it is invoked again, so queueing it here
     * would make it wait for a release it can only perform itself. */
    if (lk->owner == cur) {
        return 0;
    }
    /* Any other fresh blocking operation abandons a stale pending one. */
    abandon_pending(cur);

    if (lk->owner == K_TID_NONE && lk->qhead < 0) {
        lk->owner = cur;
        return 0;
    }
    lq_push_back(lock, cur);
    me->state = K_BLOCKED;
    me->pend = PEND_ACQUIRE;
    me->pend_obj = lock;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int cur = g_current;

    if (cur < 0 || !valid_lock(lock)) {
        return -K_EINVAL;
    }
    if (g_locks[lock].owner != cur) {
        return -K_EPERM;
    }
    abandon_pending(cur);
    release_lock(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!valid_lock(lock)) {
        return -K_EINVAL;
    }
    if (g_locks[lock].owner != K_TID_NONE || g_locks[lock].qhead >= 0) {
        return -K_EBUSY;
    }
    g_locks[lock].used = 0;
    g_locks[lock].owner = K_TID_NONE;
    g_locks[lock].qhead = K_TID_NONE;
    g_locks[lock].qtail = K_TID_NONE;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!valid_lock(lock)) {
        return K_TID_NONE;
    }
    return g_locks[lock].owner;
}

int k_cond_create(void)
{
    int i;

    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!g_conds[i].used) {
            g_conds[i].used = 1;
            g_conds[i].qhead = K_TID_NONE;
            g_conds[i].qtail = K_TID_NONE;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int cur = g_current;
    thread_slot *me;
    lock_slot *lk;

    if (cur < 0 || !valid_cond(cond) || !valid_lock(lock)) {
        return -K_EINVAL;
    }
    me = &g_threads[cur];
    lk = &g_locks[lock];

    if (me->pend == PEND_COND && me->pend_obj == cond &&
        me->pend_lock == lock) {
        /* Retry after having been signalled. */
        if (lk->owner == cur ||
            (lk->owner == K_TID_NONE &&
             (lk->qhead == cur || lk->qhead < 0))) {
            if (lk->owner != cur) {
                lq_remove(lock, cur);
                lk->owner = cur;
            }
            me->pend = PEND_NONE;
            me->pend_obj = K_HANDLE_NONE;
            me->pend_lock = K_HANDLE_NONE;
            return 0;
        }
        /* Lock still held (or an earlier signalled waiter is ahead of us):
         * stay queued at our place. */
        if (!(me->qkind == QK_LOCK && me->qobj == lock)) {
            lq_push_cond(lock, cur);
        }
        me->state = K_BLOCKED;
        return K_PENDING;
    }

    /* Fresh wait: drop any stale pending operation first. */
    abandon_pending(cur);
    if (lk->owner != cur) {
        return -K_EINVAL;
    }
    release_lock(lock);
    cq_push_back(cond, cur);
    me->pend = PEND_COND;
    me->pend_obj = cond;
    me->pend_lock = lock;
    me->state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int tid;

    if (!valid_cond(cond)) {
        return 0;
    }
    tid = cq_pop_front(cond);
    if (tid >= 0) {
        int lock = g_threads[tid].pend_lock;

        if (valid_lock(lock)) {
            lq_push_cond(lock, tid);
        } else {
            g_threads[tid].pend = PEND_NONE;
        }
        wake_thread(tid);
    }
    return 0;
}

int k_cond_broadcast(int cond)
{
    int waiting[K_MAX_THREADS];
    int count = 0;
    int tid;
    int i;

    if (!valid_cond(cond)) {
        return 0;
    }
    while (count < K_MAX_THREADS && (tid = cq_pop_front(cond)) >= 0) {
        waiting[count++] = tid;
    }
    /* Become READY in FIFO order, and move to the locks' waiter queues in that
     * same FIFO order (ahead of plain lock acquirers). */
    for (i = 0; i < count; i++) {
        wake_thread(waiting[i]);
    }
    for (i = 0; i < count; i++) {
        int lock = g_threads[waiting[i]].pend_lock;

        if (valid_lock(lock)) {
            lq_push_cond(lock, waiting[i]);
        } else {
            g_threads[waiting[i]].pend = PEND_NONE;
        }
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!valid_cond(cond)) {
        return -K_EINVAL;
    }
    if (g_conds[cond].qhead >= 0) {
        return -K_EBUSY;
    }
    g_conds[cond].used = 0;
    g_conds[cond].qhead = K_TID_NONE;
    g_conds[cond].qtail = K_TID_NONE;
    return 0;
}
