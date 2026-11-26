#include "kernel.h"

#include <setjmp.h>

/* Internal wait reasons. */
#define WK_NONE 0
#define WK_LOCK 1
#define WK_COND 2
#define WK_JOIN 3

typedef struct {
    int state;                /* K_UNUSED / K_READY / K_BLOCKED / K_EXITED */
    k_thread_fn fn;
    void *arg;
    int wait_kind;            /* WK_*: why the thread is blocked */
    int wait_obj;             /* lock/cond handle, or join target tid */
    int wait_lock;            /* lock a WK_COND waiter waits with */
    int cond_done;            /* cond_wait retry completes with 0 (holds lock) */
    unsigned long long seq;   /* READY age: scheduling order (FIFO) */
    int q_next, q_prev;       /* links in a lock/cond wait queue */
    int join_head, join_tail; /* FIFO list of threads blocked in k_join(me) */
    int j_next, j_prev;       /* links inside another thread's join list */
    jmp_buf jb;               /* armed by k_run; k_exit longjmps here */
} Thread;

typedef struct {
    int in_use;
    int owner;                /* owning tid, or K_TID_NONE */
    int q_head, q_tail;       /* FIFO wait queue */
} Lock;

typedef struct {
    int in_use;
    int q_head, q_tail;       /* FIFO wait queue */
} Cond;

static Thread threads[K_MAX_THREADS];
static Lock locks[K_MAX_LOCKS];
static Cond conds[K_MAX_CONDS];

static int cur = K_TID_NONE;        /* thread currently inside a step */
static unsigned long long seqc = 0; /* READY-age counter */

/* ------------------------------------------------------------------ */
/* wait-queue helpers: per-object head/tail, per-thread q_prev/q_next */
/* ------------------------------------------------------------------ */

static void q_push_tail(int *head, int *tail, int t) {
    threads[t].q_prev = *tail;
    threads[t].q_next = -1;
    if (*tail >= 0)
        threads[*tail].q_next = t;
    else
        *head = t;
    *tail = t;
}

static void q_push_front(int *head, int *tail, int t) {
    threads[t].q_prev = -1;
    threads[t].q_next = *head;
    if (*head >= 0)
        threads[*head].q_prev = t;
    else
        *tail = t;
    *head = t;
}

static void q_remove(int *head, int *tail, int t) {
    int p = threads[t].q_prev;
    int n = threads[t].q_next;
    if (p >= 0)
        threads[p].q_next = n;
    else
        *head = n;
    if (n >= 0)
        threads[n].q_prev = p;
    else
        *tail = p;
    threads[t].q_prev = threads[t].q_next = -1;
}

/* ------------------------------------------------------------------ */
/* join lists                                                          */
/* ------------------------------------------------------------------ */

static void join_push(int target, int joiner) {
    threads[joiner].j_prev = threads[target].join_tail;
    threads[joiner].j_next = -1;
    if (threads[target].join_tail >= 0)
        threads[threads[target].join_tail].j_next = joiner;
    else
        threads[target].join_head = joiner;
    threads[target].join_tail = joiner;
}

/* Wake every thread blocked in k_join(t), in the order they joined. */
static void wake_joiners(int t) {
    int j = threads[t].join_head;
    while (j >= 0) {
        int nx = threads[j].j_next;
        threads[j].state = K_READY;
        threads[j].seq = ++seqc;
        threads[j].wait_kind = WK_NONE;
        threads[j].wait_obj = -1;
        threads[j].j_next = threads[j].j_prev = -1;
        j = nx;
    }
    threads[t].join_head = threads[t].join_tail = -1;
}

/* ------------------------------------------------------------------ */
/* lock ownership handoff                                              */
/* ------------------------------------------------------------------ */

/* Give ownership of `lock` directly to its queue head (which becomes
 * READY; a cond waiter woken this way completes its retry with 0). */
static void wake_lock_head(int lock) {
    int h = locks[lock].q_head;
    if (h < 0)
        return;
    q_remove(&locks[lock].q_head, &locks[lock].q_tail, h);
    locks[lock].owner = h;
    if (threads[h].wait_kind == WK_COND)
        threads[h].cond_done = 1;
    threads[h].state = K_READY;
    threads[h].seq = ++seqc;
}

static int lock_valid(int lock) {
    return lock >= 0 && lock < K_MAX_LOCKS && locks[lock].in_use;
}

static int cond_valid(int cond) {
    return cond >= 0 && cond < K_MAX_CONDS && conds[cond].in_use;
}

/* ------------------------------------------------------------------ */
/* thread API                                                          */
/* ------------------------------------------------------------------ */

void k_init(void) {
    int i;
    for (i = 0; i < K_MAX_THREADS; i++) {
        threads[i].state = K_UNUSED;
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].wait_kind = WK_NONE;
        threads[i].wait_obj = -1;
        threads[i].wait_lock = -1;
        threads[i].cond_done = 0;
        threads[i].seq = 0;
        threads[i].q_next = threads[i].q_prev = -1;
        threads[i].join_head = threads[i].join_tail = -1;
        threads[i].j_next = threads[i].j_prev = -1;
    }
    for (i = 0; i < K_MAX_LOCKS; i++) {
        locks[i].in_use = 0;
        locks[i].owner = K_TID_NONE;
        locks[i].q_head = locks[i].q_tail = -1;
    }
    for (i = 0; i < K_MAX_CONDS; i++) {
        conds[i].in_use = 0;
        conds[i].q_head = conds[i].q_tail = -1;
    }
    cur = K_TID_NONE;
    seqc = 0;
}

int k_spawn(k_thread_fn fn, void *arg) {
    int i;
    if (fn == NULL)
        return K_TID_NONE;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state == K_UNUSED || threads[i].state == K_EXITED) {
            threads[i].state = K_READY;
            threads[i].fn = fn;
            threads[i].arg = arg;
            threads[i].wait_kind = WK_NONE;
            threads[i].wait_obj = -1;
            threads[i].wait_lock = -1;
            threads[i].cond_done = 0;
            threads[i].seq = ++seqc;
            threads[i].q_next = threads[i].q_prev = -1;
            threads[i].j_next = threads[i].j_prev = -1;
            /* Joiners still waiting on this tid keep waiting. */
            return i;
        }
    }
    return K_TID_NONE;
}

int k_state(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS)
        return K_UNUSED;
    return threads[tid].state;
}

int k_current(void) {
    return cur;
}

void k_yield(void) {
    if (cur == K_TID_NONE)
        return; /* outside a step: no effect */
    if (threads[cur].state == K_READY)
        threads[cur].seq = ++seqc; /* back of the READY queue */
}

void k_exit(void) {
    int t;
    if (cur == K_TID_NONE)
        return; /* outside a step: no effect */
    t = cur;
    /* Defensive: if the caller blocked earlier in this same step and kept
     * running, remove it from whatever wait queue it is in. */
    if (threads[t].state == K_BLOCKED) {
        switch (threads[t].wait_kind) {
        case WK_LOCK: {
            int l = threads[t].wait_obj;
            if (lock_valid(l))
                q_remove(&locks[l].q_head, &locks[l].q_tail, t);
            break;
        }
        case WK_COND: {
            int c = threads[t].wait_obj;
            if (cond_valid(c))
                q_remove(&conds[c].q_head, &conds[c].q_tail, t);
            break;
        }
        case WK_JOIN: {
            int u = threads[t].wait_obj;
            if (u >= 0 && u < K_MAX_THREADS) {
                int p = threads[t].j_prev;
                int n = threads[t].j_next;
                if (p >= 0)
                    threads[p].j_next = n;
                else
                    threads[u].join_head = n;
                if (n >= 0)
                    threads[n].j_prev = p;
                else
                    threads[u].join_tail = p;
                threads[t].j_next = threads[t].j_prev = -1;
            }
            break;
        }
        default:
            break;
        }
    }
    threads[t].state = K_EXITED;
    threads[t].wait_kind = WK_NONE;
    threads[t].wait_obj = -1;
    threads[t].wait_lock = -1;
    threads[t].cond_done = 0;
    wake_joiners(t);
    longjmp(threads[t].jb, 1);
}

int k_join(int tid) {
    if (tid < 0 || tid >= K_MAX_THREADS)
        return -K_EINVAL;
    if (cur == K_TID_NONE)
        return -K_EINVAL; /* join requires step context */
    if (tid == cur)
        return -K_EINVAL;
    if (threads[tid].state == K_UNUSED)
        return -K_EINVAL; /* unknown tid: no thread ever lived in this slot */
    if (threads[tid].state == K_EXITED)
        return 0; /* target already exited */
    if (threads[cur].state == K_BLOCKED)
        return K_PENDING; /* already blocked this step: do not re-enqueue */
    threads[cur].state = K_BLOCKED;
    threads[cur].wait_kind = WK_JOIN;
    threads[cur].wait_obj = tid;
    join_push(tid, cur);
    return K_PENDING;
}

/* Pick the READY thread with the smallest (age, tid). */
static int pick_ready(void) {
    int i;
    int best = -1;
    for (i = 0; i < K_MAX_THREADS; i++) {
        if (threads[i].state != K_READY)
            continue;
        if (best < 0 || threads[i].seq < threads[best].seq ||
            (threads[i].seq == threads[best].seq && i < best))
            best = i;
    }
    return best;
}

int k_run(int max_steps) {
    int saved;
    int steps = 0;
    if (max_steps < 0)
        return -1;
    saved = cur;
    while (steps < max_steps) {
        int t = pick_ready();
        if (t < 0)
            break; /* no READY thread left */
        cur = t;
        if (setjmp(threads[t].jb) == 0) {
            threads[t].fn(threads[t].arg);
            if (threads[t].state == K_READY)
                threads[t].seq = ++seqc; /* back of the READY queue */
        }
        cur = saved;
        steps++;
    }
    cur = saved;
    return steps;
}

/* ------------------------------------------------------------------ */
/* locks                                                               */
/* ------------------------------------------------------------------ */

int k_lock_create(void) {
    int i;
    for (i = 0; i < K_MAX_LOCKS; i++) {
        if (!locks[i].in_use) {
            locks[i].in_use = 1;
            locks[i].owner = K_TID_NONE;
            locks[i].q_head = locks[i].q_tail = -1;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_lock_acquire(int lock) {
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (cur == K_TID_NONE)
        return -K_EINVAL; /* acquire requires step context */
    if (locks[lock].owner == cur) {
        /* Already the owner (retry after handoff, or idempotent re-acquire). */
        threads[cur].wait_kind = WK_NONE;
        threads[cur].wait_obj = -1;
        return 0;
    }
    if (threads[cur].state == K_BLOCKED)
        return K_PENDING; /* blocked earlier this step: no duplicate enqueue */
    if (locks[lock].owner == K_TID_NONE) {
        locks[lock].owner = cur;
        threads[cur].wait_kind = WK_NONE;
        threads[cur].wait_obj = -1;
        return 0;
    }
    /* Held by someone else: FIFO wait queue, block the caller. */
    threads[cur].state = K_BLOCKED;
    threads[cur].wait_kind = WK_LOCK;
    threads[cur].wait_obj = lock;
    q_push_tail(&locks[lock].q_head, &locks[lock].q_tail, cur);
    return K_PENDING;
}

int k_lock_release(int lock) {
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (cur == K_TID_NONE)
        return -K_EINVAL; /* release requires step context */
    if (locks[lock].owner != cur)
        return -K_EPERM; /* caller is not the owner: state unchanged */
    if (locks[lock].q_head >= 0)
        wake_lock_head(lock); /* hand ownership straight to the queue head */
    else
        locks[lock].owner = K_TID_NONE;
    return 0;
}

int k_lock_destroy(int lock) {
    if (!lock_valid(lock))
        return -K_EINVAL;
    if (locks[lock].owner != K_TID_NONE || locks[lock].q_head != -1)
        return -K_EBUSY; /* held or has waiters: state unchanged */
    locks[lock].in_use = 0;
    return 0;
}

int k_lock_owner(int lock) {
    if (!lock_valid(lock))
        return K_TID_NONE;
    return locks[lock].owner;
}

/* ------------------------------------------------------------------ */
/* condition variables                                                 */
/* ------------------------------------------------------------------ */

int k_cond_create(void) {
    int i;
    for (i = 0; i < K_MAX_CONDS; i++) {
        if (!conds[i].in_use) {
            conds[i].in_use = 1;
            conds[i].q_head = conds[i].q_tail = -1;
            return i;
        }
    }
    return K_HANDLE_NONE;
}

int k_cond_wait(int cond, int lock) {
    if (!cond_valid(cond) || !lock_valid(lock))
        return -K_EINVAL;
    if (cur == K_TID_NONE)
        return -K_EINVAL; /* cond_wait requires step context */
    if (threads[cur].cond_done && locks[lock].owner == cur) {
        /* Woken by signal/broadcast and re-holding the lock: retry returns 0. */
        threads[cur].cond_done = 0;
        threads[cur].wait_kind = WK_NONE;
        threads[cur].wait_obj = -1;
        threads[cur].wait_lock = -1;
        return 0;
    }
    if (threads[cur].state == K_BLOCKED)
        return K_PENDING; /* blocked earlier this step: no duplicate enqueue */
    if (locks[lock].owner != cur)
        return -K_EINVAL; /* caller must hold the lock: state unchanged */
    /* First wait: join the condition's FIFO queue, then release the lock
     * (handing it to its queue head if any), then block. */
    threads[cur].wait_kind = WK_COND;
    threads[cur].wait_obj = cond;
    threads[cur].wait_lock = lock;
    q_push_tail(&conds[cond].q_head, &conds[cond].q_tail, cur);
    if (locks[lock].q_head >= 0)
        wake_lock_head(lock);
    else
        locks[lock].owner = K_TID_NONE;
    threads[cur].state = K_BLOCKED;
    return K_PENDING;
}

int k_cond_signal(int cond) {
    int w;
    int l;
    if (!cond_valid(cond))
        return -K_EINVAL;
    w = conds[cond].q_head;
    if (w < 0)
        return 0; /* no waiter: nothing happens, nothing remembered */
    q_remove(&conds[cond].q_head, &conds[cond].q_tail, w);
    l = threads[w].wait_lock;
    /* Move the longest-waiting waiter to the FRONT of its lock's queue. */
    q_push_front(&locks[l].q_head, &locks[l].q_tail, w);
    if (locks[l].owner == K_TID_NONE)
        wake_lock_head(l); /* lock free: the waiter takes it now */
    return 0;
}

int k_cond_broadcast(int cond) {
    int waiters[K_MAX_THREADS];
    int n = 0;
    int w;
    int i, l;
    if (!cond_valid(cond))
        return -K_EINVAL;
    w = conds[cond].q_head;
    if (w < 0)
        return 0; /* no waiter: nothing happens */
    /* Collect all waiters in FIFO order. */
    while (w >= 0) {
        waiters[n++] = w;
        w = threads[w].q_next;
    }
    conds[cond].q_head = conds[cond].q_tail = -1;
    /* Move them all to the front of their lock queues, preserving the
     * relative FIFO order (front-insert in reverse order). */
    for (i = n - 1; i >= 0; i--) {
        int t = waiters[i];
        threads[t].q_next = threads[t].q_prev = -1;
        l = threads[t].wait_lock;
        q_push_front(&locks[l].q_head, &locks[l].q_tail, t);
    }
    /* If a lock is free, only its queue head acquires it now; the rest
     * stay BLOCKED in the queue. */
    for (l = 0; l < K_MAX_LOCKS; l++) {
        if (locks[l].in_use && locks[l].owner == K_TID_NONE &&
            locks[l].q_head >= 0)
            wake_lock_head(l);
    }
    return 0;
}

int k_cond_destroy(int cond) {
    if (!cond_valid(cond))
        return -K_EINVAL;
    if (conds[cond].q_head != -1)
        return -K_EBUSY; /* waiters present: state unchanged */
    conds[cond].in_use = 0;
    return 0;
}
