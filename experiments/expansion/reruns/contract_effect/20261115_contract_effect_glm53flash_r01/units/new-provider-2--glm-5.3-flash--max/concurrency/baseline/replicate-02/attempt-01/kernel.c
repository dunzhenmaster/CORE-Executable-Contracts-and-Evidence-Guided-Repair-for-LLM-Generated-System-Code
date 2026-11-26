/*
 * Deterministic cooperative kernel with a fixed thread table, FIFO scheduling,
 * FIFO lock hand-off and FIFO condition-variable waiters.
 *
 * All bookkeeping lives in the static tables below; there is no dynamic
 * allocation, no real threading, no signals and no atomics. The caller drives
 * execution with k_run(), one step = one invocation of one READY thread's
 * function. A blocking call records a "pending" operation on the caller and
 * returns K_PENDING; when the thread is woken it is invoked again and the
 * retried call either completes or blocks again.
 */

#include "kernel.h"

/* Pending blocking call recorded for a blocked thread. */
#define P_NONE    0
#define P_ACQUIRE 1
#define P_COND    2
#define P_JOIN    3

struct k_thread {
    k_thread_fn fn;     /* function invoked for one step               */
    void *arg;          /* argument passed to fn                       */
    int state;          /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED   */
    int pending;        /* P_*: blocking call the thread is stuck in   */
    int p_lock;         /* lock a pending ACQUIRE/COND wait relates to */
    int p_cond;         /* cond a pending COND wait waits on           */
    int p_tid;          /* tid a pending JOIN waits for                */
    int in_ready;       /* thread is currently linked into rq[]        */
};

static struct k_thread th[K_MAX_THREADS];
static int cur_tid = K_TID_NONE;    /* thread currently being invoked */

/* Ready queue: FIFO of tids; head = thread that has been READY the longest. */
static int rq[K_MAX_THREADS];
static int rq_len;

/* Locks: owner plus FIFO queue of blocked acquirers and signalled waiters. */
static int lk_used[K_MAX_LOCKS];
static int lk_owner[K_MAX_LOCKS];
static int lk_wq[K_MAX_LOCKS][K_MAX_THREADS];
static int lk_wq_len[K_MAX_LOCKS];

/* Condition variables: FIFO queue of waiting threads. */
static int cd_used[K_MAX_CONDS];
static int cd_cq[K_MAX_CONDS][K_MAX_THREADS];
static int cd_cq_len[K_MAX_CONDS];

/* ------------------------------- helpers ------------------------------- */

static int lk_valid(int l)
{
    return l >= 0 && l < K_MAX_LOCKS && lk_used[l];
}

static int cd_valid(int c)
{
    return c >= 0 && c < K_MAX_CONDS && cd_used[c];
}

static void rq_append(int t)
{
    if (rq_len < K_MAX_THREADS) {
        rq[rq_len++] = t;
        th[t].in_ready = 1;
    }
}

static void rq_remove(int t)
{
    int i, j;

    for (i = 0; i < rq_len; i++) {
        if (rq[i] == t) {
            for (j = i; j < rq_len - 1; j++)
                rq[j] = rq[j + 1];
            rq_len--;
            th[t].in_ready = 0;
            return;
        }
    }
}

static int rq_pop_front(void)
{
    int t = rq[0];
    int j;

    for (j = 0; j < rq_len - 1; j++)
        rq[j] = rq[j + 1];
    rq_len--;
    th[t].in_ready = 0;
    return t;
}

/* Unblock a blocked thread: READY again, at the back of the ready queue. */
static void make_ready(int t)
{
    if (th[t].state == K_BLOCKED) {
        th[t].state = K_READY;
        if (!th[t].in_ready)
            rq_append(t);
    }
}

static void wq_push(int l, int t)
{
    if (lk_wq_len[l] < K_MAX_THREADS)
        lk_wq[l][lk_wq_len[l]++] = t;
}

static int wq_pop_front(int l)
{
    int t = lk_wq[l][0];
    int j;

    for (j = 0; j < lk_wq_len[l] - 1; j++)
        lk_wq[l][j] = lk_wq[l][j + 1];
    lk_wq_len[l]--;
    return t;
}

static void wq_insert_front(int l, int t)
{
    int j;

    if (lk_wq_len[l] >= K_MAX_THREADS)
        return;
    for (j = lk_wq_len[l]; j > 0; j--)
        lk_wq[l][j] = lk_wq[l][j - 1];
    lk_wq[l][0] = t;
    lk_wq_len[l]++;
}

static void wq_remove(int l, int t)
{
    int i, j;

    for (i = 0; i < lk_wq_len[l]; i++) {
        if (lk_wq[l][i] == t) {
            for (j = i; j < lk_wq_len[l] - 1; j++)
                lk_wq[l][j] = lk_wq[l][j + 1];
            lk_wq_len[l]--;
            return;
        }
    }
}

/* Detach a thread from every lock wait queue (a thread waits in at most one). */
static void wq_detach_everywhere(int t)
{
    int l;

    for (l = 0; l < K_MAX_LOCKS; l++)
        wq_remove(l, t);
}

static void cq_push(int c, int t)
{
    if (cd_cq_len[c] < K_MAX_THREADS)
        cd_cq[c][cd_cq_len[c]++] = t;
}

static int cq_pop_front(int c)
{
    int t = cd_cq[c][0];
    int j;

    for (j = 0; j < cd_cq_len[c] - 1; j++)
        cd_cq[c][j] = cd_cq[c][j + 1];
    cd_cq_len[c]--;
    return t;
}

/*
 * Record a thread's pending blocking call, dropping stale queue membership
 * left over from a previous pending condition wait or lock wait.
 */
static void pending_set(int t, int kind, int p_lock, int p_cond, int p_tid)
{
    if (th[t].pending == P_COND) {
        int c = th[t].p_cond;
        int i, j;

        if (c >= 0 && c < K_MAX_CONDS) {
            for (i = 0; i < cd_cq_len[c]; i++) {
                if (cd_cq[c][i] == t) {
                    for (j = i; j < cd_cq_len[c] - 1; j++)
                        cd_cq[c][j] = cd_cq[c][j + 1];
                    cd_cq_len[c]--;
                    break;
                }
            }
        }
    }
    if (th[t].pending == P_ACQUIRE)
        wq_detach_everywhere(t);
    th[t].pending = kind;
    th[t].p_lock = p_lock;
    th[t].p_cond = p_cond;
    th[t].p_tid = p_tid;
}

/*
 * Release `lock`, whose owner is the caller: hand ownership straight to the
 * longest-waiting queued thread, if any, otherwise leave it free.
 */
static void lock_release_internal(int l)
{
    if (lk_wq_len[l] > 0) {
        int w = wq_pop_front(l);

        lk_owner[l] = w;
        make_ready(w);
    } else {
        lk_owner[l] = K_TID_NONE;
    }
}

/* ---------------------------- kernel interface ------------------------- */

void k_init(void)
{
    int i, l, c;

    cur_tid = K_TID_NONE;
    rq_len = 0;
    for (i = 0; i < K_MAX_THREADS; i++) {
        th[i].fn = 0;
        th[i].arg = 0;
        th[i].state = K_UNUSED;
        th[i].pending = P_NONE;
        th[i].p_lock = K_HANDLE_NONE;
        th[i].p_cond = K_HANDLE_NONE;
        th[i].p_tid = K_TID_NONE;
        th[i].in_ready = 0;
    }
    for (l = 0; l < K_MAX_LOCKS; l++) {
        lk_used[l] = 0;
        lk_owner[l] = K_TID_NONE;
        lk_wq_len[l] = 0;
    }
    for (c = 0; c < K_MAX_CONDS; c++) {
        cd_used[c] = 0;
        cd_cq_len[c] = 0;
    }
}

int k_spawn(k_thread_fn fn, void *arg)
{
    int i;

    if (fn == 0)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (th[i].state == K_UNUSED || th[i].state == K_EXITED) {
            th[i].fn = fn;
            th[i].arg = arg;
            th[i].state = K_READY;
            th[i].in_ready = 0;
            pending_set(i, P_NONE, K_HANDLE_NONE, K_HANDLE_NONE, K_TID_NONE);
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
    return th[tid].state;
}

int k_current(void)
{
    return cur_tid;
}

int k_run(int max_steps)
{
    int done = 0;

    if (max_steps < 0)
        return -1;
    while (done < max_steps && rq_len > 0) {
        int t = rq_pop_front();

        cur_tid = t;
        th[t].fn(th[t].arg);
        cur_tid = K_TID_NONE;
        /*
         * A plain return leaves the thread READY: it goes to the back of the
         * queue. k_yield() already re-queued it; blocking or exiting took it
         * out for good.
         */
        if (th[t].state == K_READY && !th[t].in_ready)
            rq_append(t);
        done++;
    }
    return done;
}

void k_yield(void)
{
    int t = cur_tid;

    if (t == K_TID_NONE || th[t].state != K_READY)
        return;
    if (th[t].in_ready)
        rq_remove(t);        /* yielded earlier in this step: move to back */
    rq_append(t);
}

void k_exit(void)
{
    int t = cur_tid;
    int i;

    if (t == K_TID_NONE || th[t].state == K_EXITED)
        return;
    th[t].state = K_EXITED;
    if (th[t].in_ready)
        rq_remove(t);
    pending_set(t, P_NONE, K_HANDLE_NONE, K_HANDLE_NONE, K_TID_NONE);
    /* Wake everyone joined on us, lowest tid first (simultaneous wake). */
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (th[i].state == K_BLOCKED && th[i].pending == P_JOIN &&
            th[i].p_tid == t)
            make_ready(i);
    }
}

int k_join(int tid)
{
    int t = cur_tid;

    if (tid < 0 || tid >= K_MAX_THREADS || th[tid].state == K_UNUSED)
        return -K_EINVAL;
    if (tid == t)
        return -K_EINVAL;
    if (th[tid].state == K_EXITED) {
        if (t != K_TID_NONE)
            pending_set(t, P_NONE, K_HANDLE_NONE, K_HANDLE_NONE, K_TID_NONE);
        return 0;
    }
    if (t == K_TID_NONE)
        return -K_EINVAL;
    if (th[t].state == K_EXITED)
        return K_PENDING;    /* caller already terminated: nothing to record */
    th[t].state = K_BLOCKED;
    if (th[t].in_ready)
        rq_remove(t);
    pending_set(t, P_JOIN, K_HANDLE_NONE, K_HANDLE_NONE, tid);
    return K_PENDING;
}

int k_lock_create(void)
{
    int l;

    for (l = 0; l < K_MAX_LOCKS; l++) {
        if (!lk_used[l]) {
            lk_used[l] = 1;
            lk_owner[l] = K_TID_NONE;
            lk_wq_len[l] = 0;
            return l;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock)
{
    int t = cur_tid;

    if (!lk_valid(lock) || t == K_TID_NONE)
        return -K_EINVAL;
    if (th[t].state == K_EXITED)
        return K_PENDING;    /* caller terminated mid-step: nothing to do */
    if (th[t].pending == P_ACQUIRE && th[t].p_lock == lock) {
        /* Retried after a hand-off: the releaser made us the owner. */
        if (lk_owner[lock] == t) {
            pending_set(t, P_NONE, K_HANDLE_NONE, K_HANDLE_NONE, K_TID_NONE);
            return 0;
        }
        /* Defensive: still not ours; keep the queue spot and sleep again. */
        th[t].state = K_BLOCKED;
        if (th[t].in_ready)
            rq_remove(t);
        return K_PENDING;
    }
    if (lk_owner[lock] == K_TID_NONE) {
        lk_owner[lock] = t;
        return 0;
    }
    /* Held lock (possibly by the caller itself): FIFO queue and block. */
    th[t].state = K_BLOCKED;
    if (th[t].in_ready)
        rq_remove(t);
    pending_set(t, P_ACQUIRE, lock, K_HANDLE_NONE, K_TID_NONE);
    wq_push(lock, t);
    return K_PENDING;
}

int k_lock_release(int lock)
{
    int t = cur_tid;

    if (!lk_valid(lock))
        return -K_EINVAL;
    if (t == K_TID_NONE || lk_owner[lock] != t)
        return -K_EPERM;
    lock_release_internal(lock);
    return 0;
}

int k_lock_destroy(int lock)
{
    if (!lk_valid(lock))
        return -K_EINVAL;
    if (lk_owner[lock] != K_TID_NONE || lk_wq_len[lock] > 0)
        return -K_EBUSY;
    lk_used[lock] = 0;
    return 0;
}

int k_lock_owner(int lock)
{
    if (!lk_valid(lock))
        return K_TID_NONE;
    return lk_owner[lock];
}

int k_cond_create(void)
{
    int c;

    for (c = 0; c < K_MAX_CONDS; c++) {
        if (!cd_used[c]) {
            cd_used[c] = 1;
            cd_cq_len[c] = 0;
            return c;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock)
{
    int t = cur_tid;

    if (t == K_TID_NONE)
        return -K_EINVAL;
    if (th[t].pending == P_COND && th[t].p_cond == cond &&
        th[t].p_lock == lock) {
        /* Retried after a signal: wait until we own the lock again. */
        if (!lk_valid(lock)) {
            pending_set(t, P_NONE, K_HANDLE_NONE, K_HANDLE_NONE, K_TID_NONE);
            return -K_EINVAL;
        }
        if (lk_owner[lock] == t) {
            pending_set(t, P_NONE, K_HANDLE_NONE, K_HANDLE_NONE, K_TID_NONE);
            return 0;
        }
        /* Lock still held elsewhere: keep our front spot and sleep again. */
        th[t].state = K_BLOCKED;
        if (th[t].in_ready)
            rq_remove(t);
        return K_PENDING;
    }
    if (th[t].state == K_EXITED)
        return K_PENDING;    /* caller terminated mid-step: nothing to do */
    if (!cd_valid(cond) || !lk_valid(lock))
        return -K_EINVAL;
    if (lk_owner[lock] != t)
        return -K_EINVAL;    /* must be called by the owner of the lock */
    lock_release_internal(lock);    /* hand the lock on while we wait */
    th[t].state = K_BLOCKED;
    if (th[t].in_ready)
        rq_remove(t);
    pending_set(t, P_COND, lock, cond, K_TID_NONE);
    cq_push(cond, t);
    return K_PENDING;
}

int k_cond_signal(int cond)
{
    int w, l;

    if (!cd_valid(cond) || cd_cq_len[cond] == 0)
        return 0;
    w = cq_pop_front(cond);          /* longest-waiting waiter */
    l = th[w].p_lock;
    if (lk_valid(l)) {
        if (lk_owner[l] == K_TID_NONE)
            lk_owner[l] = w;         /* lock free: hand it over at once */
        else
            wq_insert_front(l, w);   /* held: next release hands it to w */
    }
    make_ready(w);
    return 0;
}

int k_cond_broadcast(int cond)
{
    int ws[K_MAX_THREADS];
    int granted[K_MAX_THREADS];
    int n, i, l;

    if (!cd_valid(cond))
        return 0;
    n = cd_cq_len[cond];
    if (n == 0)
        return 0;
    for (i = 0; i < n; i++) {
        ws[i] = cd_cq[cond][i];
        granted[i] = 0;
    }
    cd_cq_len[cond] = 0;
    for (i = 0; i < n; i++)
        make_ready(ws[i]);           /* FIFO order into the ready queue */
    for (i = 0; i < n; i++) {        /* a free lock goes to its head waiter */
        l = th[ws[i]].p_lock;
        if (lk_valid(l) && lk_owner[l] == K_TID_NONE) {
            lk_owner[l] = ws[i];
            granted[i] = 1;
        }
    }
    for (i = n - 1; i >= 0; i--) {   /* rest: front of their lock queue, FIFO */
        if (!granted[i]) {
            l = th[ws[i]].p_lock;
            if (lk_valid(l))
                wq_insert_front(l, ws[i]);
        }
    }
    return 0;
}

int k_cond_destroy(int cond)
{
    if (!cd_valid(cond))
        return -K_EINVAL;
    if (cd_cq_len[cond] > 0)
        return -K_EBUSY;
    cd_used[cond] = 0;
    return 0;
}
