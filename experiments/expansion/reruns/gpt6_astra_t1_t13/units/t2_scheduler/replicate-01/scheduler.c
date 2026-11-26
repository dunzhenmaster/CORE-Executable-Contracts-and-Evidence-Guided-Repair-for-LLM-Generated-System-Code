#include "scheduler.h"

#include <stdint.h>

struct task_entry {
    sched_task_fn fn;
    void *arg;
    int priority;
    int state;
    uint64_t ready_since;
    uint64_t sleep_left;
};

static struct task_entry tasks[SCHED_MAX_TASKS];
static uint64_t tick_clock;
static int current_tid = SCHED_TID_NONE;
static int driver_active;

static struct task_entry *find_task(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return NULL;
    return &tasks[tid - 1];
}

static void make_ready(struct task_entry *task)
{
    task->state = SCHED_READY;
    task->ready_since = tick_clock;
    task->sleep_left = 0;
}

void sched_init(void)
{
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; ++i)
        tasks[i] = (struct task_entry){0};
    tick_clock = 0;
    current_tid = SCHED_TID_NONE;
    driver_active = 0;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    int i;
    if (fn == NULL || priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX)
        return SCHED_TID_NONE;

    for (i = 0; i < SCHED_MAX_TASKS; ++i) {
        if (tasks[i].state == SCHED_UNUSED) {
            tasks[i].fn = fn;
            tasks[i].arg = arg;
            tasks[i].priority = priority;
            make_ready(&tasks[i]);
            return i + 1;
        }
    }
    /* Keep zombie slots so an exited id continues to report ZOMBIE. */
    return SCHED_TID_NONE;
}

int sched_state(int tid)
{
    struct task_entry *task = find_task(tid);
    return task == NULL ? SCHED_UNUSED : task->state;
}

int sched_current(void)
{
    return current_tid;
}

int sched_sleep(unsigned ticks)
{
    struct task_entry *task = find_task(current_tid);
    if (task == NULL)
        return -1;

    /* An exit cannot be undone by subsequent calls from the same step. */
    if (task->state == SCHED_ZOMBIE)
        return 0;

    if (ticks == 0) {
        make_ready(task);
    } else {
        task->state = SCHED_SLEEPING;
        /* Exclude the next ticks ticks; resume on the following tick. */
        task->sleep_left = (uint64_t)ticks + UINT64_C(1);
    }
    return 0;
}

int sched_wake(int tid)
{
    struct task_entry *task = find_task(tid);
    if (task == NULL || task->state != SCHED_SLEEPING)
        return 0;
    make_ready(task);
    return 1;
}

void sched_exit(void)
{
    struct task_entry *task = find_task(current_tid);
    if (task != NULL) {
        task->state = SCHED_ZOMBIE;
        task->sleep_left = 0;
    }
}

static int has_live_tasks(void)
{
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; ++i) {
        if (tasks[i].state == SCHED_READY ||
            tasks[i].state == SCHED_SLEEPING)
            return 1;
    }
    return 0;
}

static int select_ready_task(void)
{
    int best = -1;
    int i;
    for (i = 0; i < SCHED_MAX_TASKS; ++i) {
        if (tasks[i].state != SCHED_READY)
            continue;
        if (best < 0 || tasks[i].priority > tasks[best].priority ||
            (tasks[i].priority == tasks[best].priority &&
             tasks[i].ready_since < tasks[best].ready_since))
            best = i;
        /* Ascending traversal preserves the lower id on an exact tie. */
    }
    return best;
}

int sched_run(int max_ticks)
{
    int advanced = 0;
    if (max_ticks < 0)
        return -1;
    /* A callback is a single step, so do not recursively drive the clock. */
    if (driver_active)
        return 0;

    driver_active = 1;
    while (advanced < max_ticks && has_live_tasks()) {
        int i;
        int selected;
        ++tick_clock;
        ++advanced;

        for (i = 0; i < SCHED_MAX_TASKS; ++i) {
            if (tasks[i].state == SCHED_SLEEPING) {
                if (tasks[i].sleep_left != 0)
                    --tasks[i].sleep_left;
                if (tasks[i].sleep_left == 0)
                    make_ready(&tasks[i]);
            }
        }

        selected = select_ready_task();
        if (selected < 0)
            continue;

        current_tid = selected + 1;
        tasks[selected].fn(tasks[selected].arg);
        current_tid = SCHED_TID_NONE;

        /* Returning without sleeping or exiting starts a new READY wait. */
        if (tasks[selected].state == SCHED_READY)
            tasks[selected].ready_since = tick_clock;
    }
    current_tid = SCHED_TID_NONE;
    driver_active = 0;
    return advanced;
}
