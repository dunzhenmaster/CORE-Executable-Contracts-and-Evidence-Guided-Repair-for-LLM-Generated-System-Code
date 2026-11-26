#include "kernel.h"

#define KNONE (-1)

typedef struct {
    k_thread_fn fn;
    void *arg;
    int state;        /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    int cond;         /* cond handle of an in-progress k_cond_wait, else KNONE */
    int condlock;     /* lock handle of that in-progress wait */
    int join_target;  /* tid of an in-progress k_join, else KNONE */
    int inrq;         /* thread currently holds an entry in ready_q */
} kthread_t;

typedef struct {
    int used;
    int owner;                        /* tid or K_TID_NONE */
    int q[K_MAX_THREADS];             /* FIFO waiters */
    int qlen;
} klock_t;

typedef struct {
    int used;
    int q[K_MAX_THREADS];             /* FIFO waiters */
    int qlen;
} kcond_t;

static kthread_t kthreads[K_MAX_THREADS];
static int ready_q[K_MAX_THREADS];
static int ready_len;
static klock_t klocks[K_MAX_LOCKS];
static kcond_t kconds[K_MAX_CONDS];
static int join_q[K_MAX_THREADS][K_MAX_THREADS];
static int join_len[K_MAX_THREADS];
static int kcur;      /* tid of the thread being invoked, or K_TID_NONE */
static int kstep;     /* nonzero while a step is executing */
static int kyielded;  /* current thread already requeued via k_yield */

static int q_contains(const int *q, int n, int tid)
{
    int i;
    for (i = 0; i < n; i++)
        if (q[i] == tid)
            return 1;
    return 0;
}

static void q_remove_front(int *q, int *n)
{
    int i;
    for (i = 1; i < *n; i++)
        q[i - 1] = q[i];
    (*n)--;
}

/* Ready-queue invariant: a thread has an entry in ready_q iff inrq is set,
 * so a thread can never be queued twice (which previously overflowed
 * ready_q and corrupted neighbouring state). */
static void rq_append(int tid)
{
    if (kthreads[tid].inrq)
        return;
    if (ready_len >= K_MAX_THREADS)
        return;
    ready_q[ready_len++] = tid;
    kthreads[tid].inrq = 1;
}

static void rq_remove(int tid)
{
    int i;
    if (!kthreads[tid].inrq)
        return;
    for (i = 0; i < ready_len; i++) {
        if (ready_q[i] == tid) {
            int j;
            for (j = i + 1; j < ready_len; j++)
                ready_q[j - 1] = ready_q[j];
            ready_len--;
            break;
        }
    }
    kthreads[tid].inrq = 0;
}

static void make_ready(int tid)
{
    kthreads[tid].state = K_READY;
    rq_append(tid);
}

/* §5.3: owner releases; hand ownership to the front waiter, else free. */
static void lock_release_internal(klock_t *L)
{
    if (L->qlen > 0) {
        int next = L->q[0];
        q_remove_front(L->q, &L->qlen);
        L->owner = next;
        make_ready(next);
    } else {
        L->owner = K_TID_NONE;
    }
}

static void join_q_remove(int target, int tid)
{
    int i;
    for (i = 0; i < join_len[target]; i++) {
        if (join_q[target][i] == tid) {
            int j;
            for (j = i + 1; j < join_len[target]; j++)
                join_q[target][j - 1] = join_q[target][j];
            join_len[target]--;
            return;
        }
    }
}

void k_init(void)
{
    int i, j;
    for (i = 0; i < K_MAX_THREADS; i++) {
        kthreads[i].fn = NULL;
        kthreads[i].arg = NULL;
        kthreads[i].state = K_UNUSED;
        kthreads[i].cond = KNONE;
        kthreads[i].condlock = KNONE;
        kthreads[i].join_target = KNONE;
        kthreads[i].inrq = 0;
        join_len[i] = 0;
        for (j = 0; j < K_MAX_THREADS; j++)
            join_q[i][j] = 0;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        klocks[i].used = 0;
        klocks[i].owner = K_TID_NONE;
        klocks[i].qlen = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        kconds[i].used = 0;
        kconds[i].qlen = 0;
    }
    ready_len = 0;
    kcur = K_TID_NONE;
    kstep = 0;
    kyielded = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;
    if (fn == NULL)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (kthreads[i].state == K_UNUSED || kthreads[i].state == K_EXITED) {
            kthreads[i].fn = fn;
            kthreads[i].arg = arg;
            kthreads[i].state = K_READY;
            kthreads[i].cond = KNONE;
            kthreads[i].condlock = KNONE;
            kthreads[i].join_target = KNONE;
            kthreads[i].inrq = 0;
            join_len[i] = 0;
            rq_append(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return kthreads[tid].state;
}

int k_current(void)
{
    return kcur;
}

int k_run(int max_steps)
{
    int steps = 0;
    if (max_steps < 0)
        return -1;
    while (steps < max_steps) {
        int tid = K_TID_NONE;
        /* Pop the front entry; drop stale entries left behind by a thread
         * that yielded and then blocked or exited within the same step.
         * A BLOCKED/EXITED thread is never invoked (§1, §2). */
        while (ready_len > 0) {
            int t = ready_q[0];
            q_remove_front(ready_q, &ready_len);
            kthreads[t].inrq = 0;
            if (kthreads[t].state == K_READY) {
                tid = t;
                break;
            }
        }
        if (tid == K_TID_NONE)
            break;
        kyielded = 0;
        kcur = tid;
        kstep = 1;
        kthreads[tid].fn(kthreads[tid].arg);
        kstep = 0;
        kcur = K_TID_NONE;
        kyielded = 0;
        if (kthreads[tid].state == K_READY)
            rq_append(tid); /* no-op if k_yield already requeued it */
        steps++;
    }
    return steps;
}

void k_yield(void)
{
    if (!kstep || kcur == K_TID_NONE)
        return;
    if (kthreads[kcur].state != K_READY)
        return;
    if (kyielded)
        return;
    rq_append(kcur);
    kyielded = 1;
}

void k_exit(void)
{
    int t, i;
    if (!kstep || kcur == K_TID_NONE)
        return;
    t = kcur;
    rq_remove(t); /* discard a pending k_yield requeue, if any */
    kthreads[t].state = K_EXITED;
    kthreads[t].cond = KNONE;
    kthreads[t].condlock = KNONE;
    kthreads[t].join_target = KNONE;
    /* Wake every joiner, in the order they entered the join (§3). */
    for (i = 0; i < join_len[t]; i++) {
        int j = join_q[t][i];
        if (kthreads[j].state == K_BLOCKED)
            make_ready(j);
    }
    join_len[t] = 0;
}

int k_join(int tid)
{
    if (!kstep)
        return -K_EINVAL;
    /* Invalid handles and self-join are always denied, even while another
     * join is pending (§3, §14). */
    if (tid < 0 || tid >= K_MAX_THREADS || tid == kcur)
        return -K_EINVAL;
    if (kthreads[kcur].join_target != KNONE) {
        /* Retry of a pending join: it completes only once the target has
         * exited (§3, §4). */
        if (kthreads[kcur].join_target == tid) {
            if (kthreads[tid].state == K_EXITED) {
                kthreads[kcur].join_target = KNONE;
                return 0;
            }
            rq_remove(kcur);
            kthreads[kcur].state = K_BLOCKED;
            return K_PENDING;
        }
        /* A different join is requested: abandon the stale pending join so
         * its queue entry cannot wake us later for the wrong target. */
        join_q_remove(kthreads[kcur].join_target, kcur);
        kthreads[kcur].join_target = KNONE;
    }
    if (kthreads[tid].state == K_EXITED)
        return 0;
    join_q[tid][join_len[tid]++] = kcur;
    kthreads[kcur].join_target = tid;
    rq_remove(kcur);
    kthreads[kcur].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_create(void)
{
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!klocks[i].used) {
            klocks[i].used = 1;
            klocks[i].owner = K_TID_NONE;
            klocks[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    klock_t *L;
    if (lock < 0 || lock >= K_MAX_LOCKS || !klocks[lock].used)
        return -K_EINVAL;
    if (!kstep)
        return -K_EINVAL;
    L = &klocks[lock];
    if (L->owner == kcur)
        return 0; /* already the owner (retry after handoff) */
    if (L->owner == K_TID_NONE && L->qlen == 0) {
        L->owner = kcur;
        return 0;
    }
    /* Held by someone else: join the FIFO wait queue (no duplicates, §5.2). */
    if (!q_contains(L->q, L->qlen, kcur))
        L->q[L->qlen++] = kcur;
    rq_remove(kcur); /* a k_yield earlier in this step must not stick */
    kthreads[kcur].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    klock_t *L;
    if (lock < 0 || lock >= K_MAX_LOCKS || !klocks[lock].used)
        return -K_EINVAL;
    if (!kstep)
        return -K_EINVAL;
    L = &klocks[lock];
    if (L->owner != kcur)
        return -K_EPERM;
    lock_release_internal(L);
    return 0;
}

int k_lock_destroy(int lock)
{
    klock_t *L;
    if (lock < 0 || lock >= K_MAX_LOCKS || !klocks[lock].used)
        return -K_EINVAL;
    L = &klocks[lock];
    if (L->owner != K_TID_NONE || L->qlen > 0)
        return -K_EBUSY;
    L->used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (lock < 0 || lock >= K_MAX_LOCKS || !klocks[lock].used)
        return K_TID_NONE;
    return klocks[lock].owner;
}

int k_cond_create(void)
{
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!kconds[i].used) {
            kconds[i].used = 1;
            kconds[i].qlen = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    kthread_t *T;
    kcond_t *C;
    if (!kstep)
        return -K_EINVAL;
    if (cond < 0 || cond >= K_MAX_CONDS || !kconds[cond].used)
        return -K_EINVAL;
    if (lock < 0 || lock >= K_MAX_LOCKS || !klocks[lock].used)
        return -K_EINVAL;
    T = &kthreads[kcur];
    if (T->cond != KNONE) {
        /* Retry of a pending wait: we must hold the lock again (§6.9). */
        if (T->cond == cond && T->condlock == lock &&
            klocks[lock].owner == kcur) {
            T->cond = KNONE;
            T->condlock = KNONE;
            return 0;
        }
        rq_remove(kcur);
        T->state = K_BLOCKED;
        return K_PENDING;
    }
    if (klocks[lock].owner != kcur)
        return -K_EINVAL; /* caller must hold the lock */
    C = &kconds[cond];
    if (!q_contains(C->q, C->qlen, kcur))
        C->q[C->qlen++] = kcur;
    T->cond = cond;
    T->condlock = lock;
    /* Release the lock per §5.3, then block (§6.9). */
    lock_release_internal(&klocks[lock]);
    rq_remove(kcur); /* a k_yield earlier in this step must not stick */
    T->state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    kcond_t *C;
    int w, lh, i;
    klock_t *L;
    if (cond < 0 || cond >= K_MAX_CONDS || !kconds[cond].used)
        return -K_EINVAL;
    C = &kconds[cond];
    if (C->qlen == 0)
        return 0; /* no waiters: nothing is remembered (§6.10) */
    w = C->q[0];
    q_remove_front(C->q, &C->qlen);
    lh = kthreads[w].condlock;
    L = &klocks[lh];
    /* Move to the FRONT of the lock's queue (§6.10). */
    for (i = L->qlen; i > 0; i--)
        L->q[i] = L->q[i - 1];
    L->q[0] = w;
    L->qlen++;
    if (L->owner == K_TID_NONE) {
        /* Free lock: this waiter takes it immediately and becomes READY. */
        q_remove_front(L->q, &L->qlen);
        L->owner = w;
        make_ready(w);
    }
    return 0;
}

int k_cond_broadcast(int cond)
{
    kcond_t *C;
    int waiters[K_MAX_THREADS];
    int n, lh, i;
    klock_t *L;
    if (cond < 0 || cond >= K_MAX_CONDS || !kconds[cond].used)
        return -K_EINVAL;
    C = &kconds[cond];
    if (C->qlen == 0)
        return 0;
    /* Take all waiters in FIFO order. */
    n = C->qlen;
    for (i = 0; i < n; i++)
        waiters[i] = C->q[i];
    C->qlen = 0;
    /* Each waiter goes to the FRONT of its own lock's queue, FIFO order
     * preserved among waiters that share a lock (§6.11). */
    {
        int batch[K_MAX_LOCKS][K_MAX_THREADS];
        int bcnt[K_MAX_LOCKS];
        int l;
        for (l = 0; l < K_MAX_LOCKS; l++)
            bcnt[l] = 0;
        for (i = 0; i < n; i++) {
            /* collect per lock, preserving FIFO order within each batch */
            int w = waiters[i];
            lh = kthreads[w].condlock;
            batch[lh][bcnt[lh]++] = w;
        }
        for (lh = 0; lh < K_MAX_LOCKS; lh++) {
            if (bcnt[lh] == 0)
                continue;
            L = &klocks[lh];
            for (i = L->qlen - 1; i >= 0; i--)
                L->q[i + bcnt[lh]] = L->q[i];
            for (i = 0; i < bcnt[lh]; i++)
                L->q[i] = batch[lh][i];
            L->qlen += bcnt[lh];
            if (L->owner == K_TID_NONE) {
                /* Only the front waiter takes the lock; the rest stay queued. */
                q_remove_front(L->q, &L->qlen);
                L->owner = batch[lh][0];
                make_ready(batch[lh][0]);
            }
        }
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (cond < 0 || cond >= K_MAX_CONDS || !kconds[cond].used)
        return -K_EINVAL;
    if (kconds[cond].qlen > 0)
        return -K_EBUSY;
    kconds[cond].used = 0;
    return 0;
}
