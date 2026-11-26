#include "kernel.h"

#define MAXT K_MAX_THREADS
#define MAXL K_MAX_LOCKS
#define MAXC K_MAX_CONDS

/* Per-thread condition-variable wait phase. */
#define PH_NONE   0
#define PH_CONDQ  1
#define PH_RELOCK 2

typedef struct {
    int state;
    k_thread_fn fn;
    void *arg;
    unsigned long seq;      /* READY age: smaller == readier longer */
    int cond;               /* condition being waited on (PH_CONDQ/PH_RELOCK) */
    int cond_lock;          /* lock that must be reacquired */
    int phase;
    int joiners[MAXT];      /* FIFO threads blocked in k_join(this) */
    int njoiners;
    int join_ok;            /* set when a joined thread exits */
} thread_slot;

typedef struct {
    int used;
    int owner;
    int q[MAXT];            /* FIFO of blocked acquirers */
    int qn;
} lock_slot;

typedef struct {
    int used;
    int q[MAXT];            /* FIFO of waiters */
    int qn;
} cond_slot;

static thread_slot threads[MAXT];
static lock_slot locks[MAXL];
static cond_slot conds[MAXC];
static unsigned long seq_counter;
static int cur_tid;
static int stepping;

/* ---- small array helpers ------------------------------------------- */

static int arr_contains(const int *a, int n, int v)
{
    int i;
    for (i = 0; i < n; i++)
        if (a[i] == v)
            return 1;
    return 0;
}

static void arr_remove_at(int *a, int *n, int pos)
{
    int i;
    for (i = pos; i + 1 < *n; i++)
        a[i] = a[i + 1];
    (*n)--;
}

static int arr_remove_val(int *a, int *n, int v)
{
    int i;
    for (i = 0; i < *n; i++) {
        if (a[i] == v) {
            arr_remove_at(a, n, i);
            return 1;
        }
    }
    return 0;
}

static int lock_valid(int h)
{
    return h >= 0 && h < MAXL && locks[h].used;
}

static int cond_valid(int h)
{
    return h >= 0 && h < MAXC && conds[h].used;
}

/* Make a thread READY, stamping it with the current age if it was not
 * already READY (an already-READY thread keeps its age). */
static void thread_make_ready(int tid)
{
    if (threads[tid].state != K_READY) {
        threads[tid].state = K_READY;
        threads[tid].seq = seq_counter++;
    }
}

static void lockq_push_tail(int li, int tid)
{
    lock_slot *L = &locks[li];
    L->q[L->qn++] = tid;
}

static void lockq_push_front(int li, int tid)
{
    lock_slot *L = &locks[li];
    int i;
    for (i = L->qn; i > 0; i--)
        L->q[i] = L->q[i - 1];
    L->q[0] = tid;
    L->qn++;
}

static void lockq_drop(int li, int tid)
{
    arr_remove_val(locks[li].q, &locks[li].qn, tid);
}

/* Release ownership of lock li: hand it directly to the longest waiting
 * queued thread, or drop ownership. */
static void lock_release_ownership(int li)
{
    lock_slot *L = &locks[li];
    if (L->qn > 0) {
        int w = L->q[0];
        arr_remove_at(L->q, &L->qn, 0);
        L->owner = w;
        thread_make_ready(w);
    } else {
        L->owner = K_TID_NONE;
    }
}

/* ---- kernel lifecycle ---------------------------------------------- */

void k_init(void)
{
    int i, j;

    for (i = 0; i < MAXT; i++) {
        threads[i].state = K_UNUSED;
        threads[i].fn = 0;
        threads[i].arg = 0;
        threads[i].seq = 0;
        threads[i].cond = K_HANDLE_NONE;
        threads[i].cond_lock = K_HANDLE_NONE;
        threads[i].phase = PH_NONE;
        threads[i].njoiners = 0;
        threads[i].join_ok = 0;
        for (j = 0; j < MAXT; j++)
            threads[i].joiners[j] = K_TID_NONE;
    }
    for (i = 0; i < MAXL; i++) {
        locks[i].used = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].qn = 0;
        for (j = 0; j < MAXT; j++)
            locks[i].q[j] = K_TID_NONE;
    }
    for (i = 0; i < MAXC; i++) {
        conds[i].used = 0;
        conds[i].qn = 0;
        for (j = 0; j < MAXT; j++)
            conds[i].q[j] = K_TID_NONE;
    }
    seq_counter = 0;
    cur_tid = K_TID_NONE;
    stepping = 0;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == 0)
        return K_TID_NONE;
    for (i = 0; i < MAXT; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i].state = K_READY;
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].seq = seq_counter++;
            threads[i].cond = K_HANDLE_NONE;
            threads[i].cond_lock = K_HANDLE_NONE;
            threads[i].phase = PH_NONE;
            threads[i].join_ok = 0;
            /* joiners of an unused slot keep waiting for this generation */
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= MAXT)
        return K_UNUSED;
    return threads[tid].state;
}

int k_current(void)
{
    return stepping ? cur_tid : K_TID_NONE;
}

int k_run(int max_steps)
{
    int steps = 0;

    if (max_steps < 0)
        return -1;
    while (steps < max_steps) {
        int pick = K_TID_NONE;
        int i;

        for (i = 0; i < MAXT; i++) {
            if (threads[i].state != K_READY)
                continue;
            if (stepping && i == cur_tid)
                continue;
            if (pick == K_TID_NONE) {
                pick = i;
            } else if (threads[i].seq < threads[pick].seq) {
                pick = i;
            } else if (threads[i].seq == threads[pick].seq && i < pick) {
                pick = i;
            }
        }
        if (pick == K_TID_NONE)
            break;

        cur_tid = pick;
        stepping = 1;
        threads[pick].fn(threads[pick].arg);
        stepping = 0;
        cur_tid = K_TID_NONE;

        /* Still READY after its step: back of the READY queue. */
        if (threads[pick].state == K_READY)
            threads[pick].seq = seq_counter++;
        steps++;
    }
    return steps;
}

void k_yield(void)
{
    /* The step's caller is requeued when its function returns; yielding has
     * no other observable effect inside the step. */
}

void k_exit(void)
{
    int me, i;

    if (!stepping)
        return;
    me = cur_tid;

    /* Drop any queue membership (defensive; a running thread normally has
     * none). */
    for (i = 0; i < MAXL; i++) {
        if (locks[i].used)
            lockq_drop(i, me);
    }
    for (i = 0; i < MAXC; i++) {
        if (conds[i].used)
            arr_remove_val(conds[i].q, &conds[i].qn, me);
    }
    threads[me].phase = PH_NONE;
    threads[me].cond = K_HANDLE_NONE;
    threads[me].cond_lock = K_HANDLE_NONE;

    threads[me].state = K_EXITED;

    /* Wake every joiner in join-entry order. */
    for (i = 0; i < threads[me].njoiners; i++) {
        int j = threads[me].joiners[i];
        threads[j].join_ok = 1;
        thread_make_ready(j);
    }
    threads[me].njoiners = 0;
}

int k_join(int tid)
{
    int me;

    if (!stepping)
        return -K_EINVAL;
    if (tid < 0 || tid >= MAXT)
        return -K_EINVAL;
    me = cur_tid;
    if (tid == me)
        return -K_EINVAL;
    if (threads[tid].state == K_UNUSED)
        return -K_EINVAL;

    if (threads[me].join_ok) {
        threads[me].join_ok = 0;
        return 0;
    }
    if (threads[tid].state == K_EXITED)
        return 0;

    if (!arr_contains(threads[tid].joiners, threads[tid].njoiners, me))
        threads[tid].joiners[threads[tid].njoiners++] = me;
    threads[me].state = K_BLOCKED;
    return K_PENDING;
}

/* ---- locks --------------------------------------------------------- */

int k_lock_create(void)
{
    int i;

    for (i = 0; i < MAXL; i++) {
        if (!locks[i].used) {
            locks[i].used = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int me;

    if (!stepping)
        return -K_EINVAL;
    if (!lock_valid(lock))
        return -K_EINVAL;

    me = cur_tid;
    if (locks[lock].owner == me)
        return 0;                       /* handed off to us already */
    if (locks[lock].owner == K_TID_NONE) {
        locks[lock].owner = me;
        return 0;
    }
    if (!arr_contains(locks[lock].q, locks[lock].qn, me))
        lockq_push_tail(lock, me);
    threads[me].state = K_BLOCKED;
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (!stepping || locks[lock].owner != cur_tid)
        return -K_EPERM;
    lock_release_ownership(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].qn > 0)
        return -K_EBUSY;
    locks[lock].used = 0;
    locks[lock].owner = K_TID_NONE;
    locks[lock].qn = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock))
        return K_TID_NONE;
    return locks[lock].owner;
}

/* ---- condition variables ------------------------------------------- */

int k_cond_create(void)
{
    int i;

    for (i = 0; i < MAXC; i++) {
        if (!conds[i].used) {
            conds[i].used = 1;
            conds[i].qn = 0;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int me;

    if (!stepping)
        return -K_EINVAL;
    me = cur_tid;

    /* Retry after being signalled: complete once we own the lock again. */
    if (threads[me].phase == PH_RELOCK) {
        int li = threads[me].cond_lock;
        if (lock_valid(li) && locks[li].owner == me) {
            threads[me].phase = PH_NONE;
            threads[me].cond = K_HANDLE_NONE;
            threads[me].cond_lock = K_HANDLE_NONE;
            return 0;
        }
        threads[me].state = K_BLOCKED;
        return K_PENDING;
    }
    if (threads[me].phase != PH_NONE)
        return -K_EINVAL;
    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;
    if (locks[lock].owner != me)
        return -K_EINVAL;

    conds[cond].q[conds[cond].qn++] = me;
    threads[me].cond = cond;
    threads[me].cond_lock = lock;
    threads[me].phase = PH_CONDQ;

    /* Release the lock with the normal handoff rule. */
    lock_release_ownership(lock);

    threads[me].state = K_BLOCKED;
    return K_PENDING;
}

/* Move one waiter (already removed from the condition queue) onto its lock:
 * take ownership when the lock is free, otherwise join the front of the lock
 * queue.  Ownership is only handed over by k_lock_release(), so a waiter that
 * joins a held lock's queue stays BLOCKED: it must not run until the lock has
 * actually been released to it. */
static void cond_waiter_relock(int w)
{
    int li = threads[w].cond_lock;

    threads[w].phase = PH_RELOCK;
    if (lock_valid(li)) {
        if (locks[li].owner == K_TID_NONE) {
            locks[li].owner = w;
            thread_make_ready(w);
        } else {
            lockq_push_front(li, w);
        }
    } else {
        thread_make_ready(w);
    }
}

int k_cond_signal(int cond)
{
    cond_slot *C;
    int w;

    if (!cond_valid(cond))
        return -K_EINVAL;
    C = &conds[cond];
    if (C->qn == 0)
        return 0;

    w = C->q[0];
    arr_remove_at(C->q, &C->qn, 0);
    cond_waiter_relock(w);
    return 0;
}

int k_cond_broadcast(int cond)
{
    cond_slot *C;
    int ws[MAXT];
    int n, i, k;

    if (!cond_valid(cond))
        return -K_EINVAL;
    C = &conds[cond];
    n = C->qn;
    if (n == 0)
        return 0;

    for (i = 0; i < n; i++)
        ws[i] = C->q[i];
    C->qn = 0;
    for (i = 0; i < n; i++)
        threads[ws[i]].phase = PH_RELOCK;

    /* Group waiters by lock, preserving FIFO order, and move each group to
     * the front of its lock queue as one ordered block. */
    for (k = 0; k < n; k++) {
        int li = threads[ws[k]].cond_lock;
        int group[MAXT];
        int gn = 0;
        int start = 0;
        int first = 1;

        for (i = 0; i < k; i++) {
            if (threads[ws[i]].cond_lock == li) {
                first = 0;
                break;
            }
        }
        if (!first)
            continue;

        if (!lock_valid(li)) {
            for (i = k; i < n; i++) {
                if (threads[ws[i]].cond_lock == li)
                    thread_make_ready(ws[i]);
            }
            continue;
        }

        for (i = 0; i < n; i++) {
            if (threads[ws[i]].cond_lock == li)
                group[gn++] = ws[i];
        }
        if (locks[li].owner == K_TID_NONE && gn > 0) {
            locks[li].owner = group[0];
            thread_make_ready(group[0]);
            start = 1;
        }
        if (gn - start > 0) {
            int addn = gn - start;
            for (i = locks[li].qn - 1; i >= 0; i--)
                locks[li].q[i + addn] = locks[li].q[i];
            for (i = 0; i < addn; i++)
                locks[li].q[i] = group[start + i];
            locks[li].qn += addn;
        }
        /* The queued waiters stay BLOCKED until k_lock_release() hands the
         * lock to them in FIFO order. */
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (conds[cond].qn > 0)
        return -K_EBUSY;
    conds[cond].used = 0;
    conds[cond].qn = 0;
    return 0;
}
