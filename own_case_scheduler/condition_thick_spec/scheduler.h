#ifndef SCHEDULER_H
#define SCHEDULER_H

#include <stddef.h>

/*
 * Small deterministic priority scheduler, driven by explicit scheduling ticks.
 *
 * Model
 * -----
 * There is no concurrency and no OS thread: the caller drives the system with
 * sched_run(), which advances a clock one tick at a time. A tick advances the
 * clock by one; if at least one task is READY, exactly one READY task's
 * function is invoked once during that tick. A task function is a "step": if it
 * simply returns, the task stays READY and will be selected again; to pause it
 * calls sched_sleep(); to finish it calls sched_exit().
 *
 * Ticks are numbered 1, 2, 3, ...  Tick k is the k-th tick advanced.
 *
 * Policy
 * ------
 * - At each tick the READY task with the highest priority is selected; among
 *   tasks of equal priority the one that has been READY the longest is
 *   selected (FIFO), and remaining ties are broken by the lower task id first.
 * - A task that calls sched_sleep(n) during tick k is not invoked during the
 *   next n ticks (k+1 .. k+n); it is eligible again from tick k+n+1.
 *   sched_sleep(0) skips no tick: the task stays READY and is eligible on the
 *   next tick.
 * - sched_wake(tid) makes a SLEEPING task READY immediately (eligible from the
 *   next tick) and discards its remaining sleep. Waking a task that is not
 *   sleeping has no effect.
 * - sched_sleep() and sched_exit() mark the calling task's state and return to
 *   the caller; the task function should return promptly afterwards.
 */

#define SCHED_MAX_TASKS   64
#define SCHED_PRIO_MIN    0     /* lowest priority  */
#define SCHED_PRIO_MAX    7     /* highest priority */
#define SCHED_TID_NONE    (-1)

/* Values returned by sched_state(). */
#define SCHED_UNUSED      0     /* slot never used, or tid unknown */
#define SCHED_READY       1     /* eligible to be selected */
#define SCHED_SLEEPING    2     /* becomes READY when its sleep expires */
#define SCHED_ZOMBIE      3     /* exited; never selectable again */

typedef void (*sched_task_fn)(void *arg);

/* Reset all scheduler state: drop every task, reset the clock and the task
 * table. Called once before anything else. */
void sched_init(void);

/* Create a task in READY state with the given priority. The slot of a task
 * that has exited is reusable by later spawns.
 * Returns the task id (>= 1), or SCHED_TID_NONE if no slot is free, the
 * priority is outside [SCHED_PRIO_MIN, SCHED_PRIO_MAX], or fn is NULL. */
int sched_spawn(sched_task_fn fn, void *arg, int priority);

/* State of the task with this id; SCHED_UNUSED for an unknown id. */
int sched_state(int tid);

/* Id of the task currently being invoked, or SCHED_TID_NONE outside a task. */
int sched_current(void);

/* Suspend the calling task for the next `ticks` ticks (see Policy above).
 * Any unsigned value must be handled without wrapping into "ready
 * immediately". Returns 0 on success, -1 if called outside a task. */
int sched_sleep(unsigned ticks);

/* Wake a sleeping task early. Returns 1 if this call woke the task (it was
 * SLEEPING), 0 otherwise (ready, zombie, or unknown id). May be called from
 * inside a task or from the driver. */
int sched_wake(int tid);

/* Terminate the calling task. After this call the task must never be invoked
 * again. Called outside a task it has no effect. */
void sched_exit(void);

/* Advance the clock by at most max_ticks ticks and return the number of ticks
 * actually advanced. Stops early when no task is READY and no task is
 * SLEEPING (the clock could never make anything runnable again). Returns -1 if
 * max_ticks < 0. */
int sched_run(int max_ticks);

#endif /* SCHEDULER_H */
