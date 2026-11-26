#ifndef SCHEDULER_H
#define SCHEDULER_H

#include <stddef.h>

/*
 * Small deterministic priority scheduler, driven by explicit scheduling ticks.
 *
 * The caller drives the system with sched_run(): one tick advances the clock by
 * one, and during a tick exactly one READY task's function is invoked once (if
 * any task is READY). A task function is a "step": if it simply returns the
 * task stays READY and will be selected again; to pause it calls
 * sched_sleep(); to finish it calls sched_exit().
 *
 * Higher priority values are more important: the READY task with the highest
 * priority is selected first. Among tasks of equal priority the one that has
 * been READY the longest is selected first, and remaining ties are broken by
 * the lower task id. Ticks are numbered 1, 2, 3, ...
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

/* Reset all scheduler state. Called once before anything else. */
void sched_init(void);

/* Create a task in READY state with the given priority. Returns the task id
 * (>= 1), or SCHED_TID_NONE if the task cannot be created. */
int sched_spawn(sched_task_fn fn, void *arg, int priority);

/* State of the task with this id; SCHED_UNUSED for an unknown id. */
int sched_state(int tid);

/* Id of the task currently being invoked, or SCHED_TID_NONE outside a task. */
int sched_current(void);

/* Suspend the calling task for the next `ticks` ticks. Returns 0 on success,
 * -1 if called outside a task. */
int sched_sleep(unsigned ticks);

/* Wake a sleeping task early. Returns 1 if this call woke the task, 0
 * otherwise. */
int sched_wake(int tid);

/* Terminate the calling task. */
void sched_exit(void);

/* Advance the clock by at most max_ticks ticks and return the number of ticks
 * actually advanced. Returns -1 if max_ticks < 0. */
int sched_run(int max_ticks);

#endif /* SCHEDULER_H */
