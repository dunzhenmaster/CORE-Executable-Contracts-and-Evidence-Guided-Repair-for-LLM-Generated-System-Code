#include "kernel.h"

#define QCAP K_MAX_THREADS
#define HNONE K_HANDLE_NONE

typedef struct {
    int used;            /* slot in use (thread spawned)            */
    int state;           /* K_UNUSED/K_READY/K_BLOCKED/K_EXITED     */
    k_thread_fn fn;
    void *arg;
    int in_ready;        /* currently present in the READY queue    */
    int pending_cond;    /* cond handle while in a cond-wait cycle  */
    int cond_lock;       /* lock handle paired with the cond wait   */
} k_thread_t;

typedef struct {
    int used;
    int owner;           /* tid or K_TID_NONE                       */
    int q[QCAP];         /* FIFO wait queue                         */
    int qn;
} k_lock_t;

typedef struct {
    int used;
    int q[QCAP];         /* FIFO wait queue                         */
    int qn;
} k_cond_t;

static k_thread_t thr[K_MAX_THREADS];
static k_lock_t  locks[K_MAX_LOCKS];
static k_cond_t  conds[K_MAX_CONDS];

/* READY queue: head at index 0. */
static int ready_q[QCAP];
static int ready_n;

/* Join waiters, FIFO by the time they entered k_join. */
static int join_w[QCAP];    /* waiter tid   */
static int join_t[QCAP];    /* target tid   */
static int join_n;

static int cur = K_TID_NONE;

static int in_step(void) { return cur != K_TID_NONE; }

/* ---- READY queue helpers ---- */

static void ready_push(int tid)
{
    if (thr[tid].in_ready) return;
    ready_q[ready_n++] = tid;
    thr[tid].in_ready = 1;
}

static void ready_remove(int tid)
{
    int i;
    for (i = 0; i < ready_n; i++) {
        if (ready_q[i] == tid) {
            int j;
            for (j = i; j < ready_n - 1; j++) ready_q[j] = ready_q[j + 1];
            ready_n--;
            break;
        }
    }
    thr[tid].in_ready = 0;
}

/* ---- lock wait queue helpers ---- */

static int lq_contains(int lock, int tid)
{
    int i;
    for (i = 0; i < locks[lock].qn; i++)
        if (locks[lock].q[i] == tid) return 1;
    return 0;
}

static void lq_push_back(int lock, int tid)
{
    locks[lock].q[locks[lock].qn++] = tid;
}

static void lq_push_front(int lock, int tid)
{
    int i;
    for (i = locks[lock].qn; i > 0; i--) locks[lock].q[i] = locks[lock].q[i - 1];
    locks[lock].q[0] = tid;
    locks[lock].qn++;
}

static int lq_pop_front(int lock)
{
    int w = locks[lock].q[0];
    int i;
    for (i = 0; i < locks[lock].qn - 1; i++) locks[lock].q[i] = locks[lock].q[i + 1];
    locks[lock].qn--;
    return w;
}

/* §5.3 release with ownership transfer to the longest-waiting queued
 * thread, if any. No permission check, no step-context requirement. */
static void lock_release_internal(int lock)
{
    if (locks[lock].qn > 0) {
        int w = lq_pop_front(lock);
        locks[lock].owner = w;
        thr[w].state = K_READY;
        ready_push(w);
    } else {
        locks[lock].owner = K_TID_NONE;
    }
}

static int lock_valid(int h)
{
    return h >= 0 && h < K_MAX_LOCKS && locks[h].used;
}

static int cond_valid(int h)
{
    return h >= 0 && h < K_MAX_CONDS && conds[h].used;
}

/* ---- thread lifecycle ---- */

void k_init(void)
{
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        thr[i].used = 0;
        thr[i].state = K_UNUSED;
        thr[i].fn = (k_thread_fn)0;
        thr[i].arg = (void *)0;
        thr[i].in_ready = 0;
        thr[i].pending_cond = HNONE;
        thr[i].cond_lock = HNONE;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].used = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].qn = 0;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        conds[i].used = 0;
        conds[i].qn = 0;
    }
    ready_n = 0;
    join_n = 0;
    cur = K_TID_NONE;
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;
    if (fn == (k_thread_fn)0) return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (thr[i].state == K_UNUSED || thr[i].state == K_EXITED) {
            thr[i].used = 1;
            thr[i].fn = fn;
            thr[i].arg = arg;
            thr[i].state = K_READY;
            thr[i].in_ready = 0;
            thr[i].pending_cond = HNONE;
            thr[i].cond_lock = HNONE;
            ready_push(i);
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid)
{
    if (tid < 0 || tid >= K_MAX_THREADS) return K_UNUSED;
    return thr[tid].state;
}

int k_current(void)
{
    return cur;
}

int k_run(int max_steps)
{
    int steps = 0;
    if (max_steps < 0) return -1;
    while (steps < max_steps && ready_n > 0) {
        int tid = ready_q[0];
        int i;
        for (i = 0; i < ready_n - 1; i++) ready_q[i] = ready_q[i + 1];
        ready_n--;
        thr[tid].in_ready = 0;

        cur = tid;
        thr[tid].fn(thr[tid].arg);
        cur = K_TID_NONE;
        steps++;

        /* A thread that simply returned (or yielded) stays READY and
         * goes to the back of the queue. BLOCKED/EXITED stay out. */
        if (thr[tid].state == K_READY && !thr[tid].in_ready)
            ready_push(tid);
    }
    return steps;
}

void k_yield(void)
{
    if (!in_step()) return;
    if (thr[cur].state != K_READY) return;
    if (!thr[cur].in_ready) ready_push(cur); /* immediately to the back */
}

void k_exit(void)
{
    int i;
    if (!in_step()) return;
    thr[cur].state = K_EXITED;
    if (thr[cur].in_ready) ready_remove(cur);

    /* Wake every thread blocked in k_join(this tid), in join order. */
    for (i = 0; i < join_n; i++) {
        if (join_t[i] == cur) {
            int w = join_w[i];
            int j;
            for (j = i; j < join_n - 1; j++) {
                join_w[j] = join_w[j + 1];
                join_t[j] = join_t[j + 1];
            }
            join_n--;
            i--;
            thr[w].state = K_READY;
            ready_push(w);
        }
    }
}

int k_join(int tid)
{
    if (!in_step()) return -K_EINVAL;           /* §14 */
    if (tid < 0 || tid >= K_MAX_THREADS) return -K_EINVAL;
    if (tid == cur) return -K_EINVAL;
    if (thr[tid].state == K_UNUSED) return -K_EINVAL;   /* §3 unknown tid */
    if (thr[tid].state == K_EXITED) return 0;

    /* Block the caller until the target exits. */
    join_w[join_n] = cur;
    join_t[join_n] = tid;
    join_n++;
    thr[cur].state = K_BLOCKED;
    if (thr[cur].in_ready) ready_remove(cur);
    return K_PENDING;
}

/* ---- locks ---- */

int k_lock_create(void)
{
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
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
    if (!lock_valid(lock) || !in_step()) return -K_EINVAL;
    if (locks[lock].owner == cur) return 0;     /* already owner (retry) */
    if (locks[lock].owner == K_TID_NONE) {
        locks[lock].owner = cur;
        return 0;
    }
    /* Held by someone else: FIFO queue, no duplicate enqueue. */
    if (!lq_contains(lock, cur)) lq_push_back(lock, cur);
    thr[cur].state = K_BLOCKED;
    if (thr[cur].in_ready) ready_remove(cur);
    return K_PENDING;
}

int k_lock_release(int lock)
{
    if (!lock_valid(lock) || !in_step()) return -K_EINVAL;
    if (locks[lock].owner != cur) return -K_EPERM;
    lock_release_internal(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lock_valid(lock)) return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].qn > 0) return -K_EBUSY;
    locks[lock].used = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lock_valid(lock)) return K_TID_NONE;
    return locks[lock].owner;
}

/* ---- condition variables ---- */

int k_cond_create(void)
{
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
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
    if (!cond_valid(cond) || !lock_valid(lock) || !in_step()) return -K_EINVAL;

    if (thr[cur].pending_cond != HNONE) {
        /* Retried after being woken: we must already hold the lock. */
        if (locks[lock].owner == cur) {
            thr[cur].pending_cond = HNONE;
            thr[cur].cond_lock = HNONE;
            return 0;
        }
        /* Still waiting for the lock: stay blocked in its queue. */
        if (!lq_contains(lock, cur)) lq_push_front(lock, cur);
        thr[cur].state = K_BLOCKED;
        if (thr[cur].in_ready) ready_remove(cur);
        return K_PENDING;
    }

    /* First wait: caller must own the lock. */
    if (locks[lock].owner != cur) return -K_EINVAL;

    conds[cond].q[conds[cond].qn++] = cur;
    thr[cur].pending_cond = cond;
    thr[cur].cond_lock = lock;
    lock_release_internal(lock);               /* §6.9 handover rules */
    thr[cur].state = K_BLOCKED;
    if (thr[cur].in_ready) ready_remove(cur);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int w, lock;
    if (!cond_valid(cond)) return -K_EINVAL;
    if (conds[cond].qn == 0) return 0;         /* not remembered */

    w = conds[cond].q[0];
    {
        int i;
        for (i = 0; i < conds[cond].qn - 1; i++) conds[cond].q[i] = conds[cond].q[i + 1];
        conds[cond].qn--;
    }
    lock = thr[w].cond_lock;

    /* Move to the front of its lock queue; grant directly if the lock
     * is free. */
    if (locks[lock].owner == K_TID_NONE) {
        locks[lock].owner = w;
        thr[w].state = K_READY;
        ready_push(w);
    } else {
        lq_push_front(lock, w);                /* stays K_BLOCKED */
    }
    return 0;
}

int k_cond_broadcast(int cond)
{
    int ws[QCAP], wn, i;
    int pfx[K_MAX_LOCKS][QCAP], pfxn[K_MAX_LOCKS];

    if (!cond_valid(cond)) return -K_EINVAL;
    if (conds[cond].qn == 0) return 0;

    /* Extract all waiters in FIFO order. */
    wn = conds[cond].qn;
    for (i = 0; i < wn; i++) ws[i] = conds[cond].q[i];
    conds[cond].qn = 0;

    for (i = 0; i < K_MAX_LOCKS; i++) pfxn[i] = 0;

    /* The longest-waiting waiter is the queue head; if its lock is free
     * only it takes ownership immediately. Everyone else is prepended
     * to their lock's queue, preserving FIFO order among the woken. */
    for (i = 0; i < wn; i++) {
        int w = ws[i];
        int lock = thr[w].cond_lock;
        if (i == 0 && locks[lock].owner == K_TID_NONE) {
            locks[lock].owner = w;
            thr[w].state = K_READY;
            ready_push(w);
        } else {
            pfx[lock][pfxn[lock]++] = w;
        }
    }

    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (pfxn[i] > 0) {
            int oldn = locks[i].qn;
            int j;
            for (j = oldn - 1; j >= 0; j--)
                locks[i].q[j + pfxn[i]] = locks[i].q[j];
            for (j = 0; j < pfxn[i]; j++)
                locks[i].q[j] = pfx[i][j];
            locks[i].qn = oldn + pfxn[i];
        }
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cond_valid(cond)) return -K_EINVAL;
    if (conds[cond].qn > 0) return -K_EBUSY;
    conds[cond].used = 0;
    return 0;
}
