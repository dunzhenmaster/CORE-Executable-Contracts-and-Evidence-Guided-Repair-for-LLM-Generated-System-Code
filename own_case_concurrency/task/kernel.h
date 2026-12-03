#ifndef KERNEL_H
#define KERNEL_H

#include <stddef.h>

/*
 * Deterministic cooperative kernel with explicit scheduling steps.
 *
 * Model
 * -----
 * There is no real concurrency: the caller drives the system with k_run(), which
 * executes scheduling steps. One step invokes one READY thread's function once.
 * A thread function is a "step": if it simply returns, the thread stays READY and
 * will be invoked again; a blocking call (lock acquire, condition wait, join)
 * blocks the caller; k_exit() terminates the caller.
 *
 * Policy
 * ------
 * - The READY thread that has been READY the longest runs next (FIFO); ties in
 *   age are broken by the lower thread id. A thread that returns from its
 *   function, or calls k_yield(), goes to the back of the READY queue.
 * - k_run() stops when no thread is READY (blocked threads can only be unblocked
 *   by READY threads).
 *
 * Locks
 * -----
 * - A lock is owned by at most one thread. Threads that call k_lock_acquire on a
 *   held lock queue up in FIFO order.
 * - k_lock_release() by the owner hands ownership directly to the longest-waiting
 *   queued thread, if any (a woken thread cannot be overtaken by a thread that is
 *   merely READY). Releasing a lock the caller does not own returns -K_EPERM.
 * - k_lock_destroy() frees the handle for later k_lock_create() calls. It fails
 *   with -K_EBUSY while the lock is owned or has queued waiters.
 *
 * Condition variables
 * -------------------
 * - k_cond_wait(cond, lock) must be called by the owner of `lock`; it releases
 *   the lock and blocks. It returns with the lock owned again.
 * - k_cond_signal(cond) moves the longest-waiting waiter of that condition to the
 *   front of the lock's queue. The waiter stays BLOCKED until it owns the lock: if
 *   the lock is free it takes ownership at once and becomes READY, and its
 *   k_cond_wait() returns only once the lock is owned again. Signalling a
 *   condition with no waiter does nothing. k_cond_broadcast() does the same for
 *   every waiter, in FIFO order.
 */

#define K_MAX_THREADS 8
#define K_MAX_LOCKS   8
#define K_MAX_CONDS   8

#define K_TID_NONE    (-1)
#define K_HANDLE_NONE (-1)

/* Values returned by k_state(). */
#define K_UNUSED  0
#define K_READY   1
#define K_BLOCKED 2
#define K_EXITED  3

/* Error codes (returned negated). */
#define K_EINVAL  1
#define K_EBUSY   2
#define K_EPERM   3

/*
 * Blocking calls (k_lock_acquire, k_cond_wait, k_join) return 0 when the
 * operation has completed. When it cannot complete yet they block the caller and
 * return K_PENDING; the thread function must return immediately in that case,
 * and the kernel will invoke it again later, when the call is retried (and will
 * then either complete or block again).
 */
#define K_PENDING 1

typedef void (*k_thread_fn)(void *arg);

/* Reset all kernel state: drop every thread, lock and condition variable. */
void k_init(void);

/* Create a thread in READY state. Returns a tid (0 .. K_MAX_THREADS-1), or
 * K_TID_NONE if the table is full or fn is NULL. The slot of an exited thread is
 * reusable by later spawns. */
int k_spawn(k_thread_fn fn, void *arg);

/* State of a thread; K_UNUSED for an unknown tid. */
int k_state(int tid);

/* Tid of the thread currently being invoked, or K_TID_NONE outside a step. */
int k_current(void);

/* Execute at most max_steps steps and return the number executed. Returns -1 if
 * max_steps < 0. */
int k_run(int max_steps);

/* Give up the rest of this step's turn: the caller stays READY but goes to the
 * back of the READY queue. */
void k_yield(void);

/* Terminate the caller: the thread becomes K_EXITED and is never invoked again.
 * Called outside a step it has no effect. */
void k_exit(void);

/* Block until the target thread has exited. Returns 0 or K_PENDING; -K_EINVAL
 * for an unknown tid or for joining the caller itself. A join on an already
 * exited thread returns immediately. */
int k_join(int tid);

/* Lock objects. Handles are >= 0, or K_HANDLE_NONE when the table is full. */
int k_lock_create(void);
int k_lock_acquire(int lock);          /* 0 / K_PENDING, or -K_EINVAL       */
int k_lock_release(int lock);          /* 0, or -K_EINVAL / -K_EPERM        */
int k_lock_destroy(int lock);          /* 0, or -K_EINVAL / -K_EBUSY        */
int k_lock_owner(int lock);            /* tid, or K_TID_NONE                */

/* Condition variables. */
int k_cond_create(void);
int k_cond_wait(int cond, int lock);   /* 0 / K_PENDING, or -K_EINVAL       */
int k_cond_signal(int cond);           /* 0                                 */
int k_cond_broadcast(int cond);        /* 0                                 */
int k_cond_destroy(int cond);          /* 0, or -K_EINVAL / -K_EBUSY        */

#endif /* KERNEL_H */
