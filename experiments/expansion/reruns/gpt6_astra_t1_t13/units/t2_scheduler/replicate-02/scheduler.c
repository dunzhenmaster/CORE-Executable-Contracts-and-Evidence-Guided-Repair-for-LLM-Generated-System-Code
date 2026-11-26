#include "scheduler.h"
#include <stdint.h>
#include <string.h>

struct sched_task {
    sched_task_fn fn;
    void *arg;
    int priority;
    int state;
    uint64_t ready_since;
    uint64_t sleep_left;
};

static struct sched_task tasks[SCHED_MAX_TASKS];
static uint64_t clock_tick;
static int current_slot = -1;
static int running;

static int slot_for(int tid)
{
    if (tid < 1 || tid > SCHED_MAX_TASKS)
        return -1;
    return tid - 1;
}

static void make_ready(struct sched_task *task)
{
    task->state = SCHED_READY;
    task->ready_since = clock_tick;
    task->sleep_left = 0;
}

void sched_init(void)
{
    memset(tasks, 0, sizeof(tasks));
    clock_tick = 0;
    current_slot = -1;
    running = 0;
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
    return SCHED_TID_NONE;
}

int sched_state(int tid)
{
    int slot = slot_for(tid);
    return slot < 0 ? SCHED_UNUSED : tasks[slot].state;
}

int sched_current(void)
{
    return current_slot < 0 ? SCHED_TID_NONE : current_slot + 1;
}

int sched_sleep(unsigned ticks)
{
    struct sched_task *task;

    if (current_slot < 0)
        return -1;
    task = &tasks[current_slot];
    if (task->state == SCHED_ZOMBIE)
        return 0;
    if (ticks == 0) {
        make_ready(task);
    } else {
        task->state = SCHED_SLEEPING;
        /* A call during tick T skips T+1 through T+ticks. */
        task->sleep_left = (uint64_t)ticks + UINT64_C(1);
    }
    return 0;
}

int sched_wake(int tid)
{
    int slot = slot_for(tid);

    if (slot < 0 || tasks[slot].state != SCHED_SLEEPING)
        return 0;
    make_ready(&tasks[slot]);
    return 1;
}

void sched_exit(void)
{
    if (current_slot >= 0) {
        tasks[current_slot].state = SCHED_ZOMBIE;
        tasks[current_slot].sleep_left = 0;
    }
}

static void advance_sleepers(void)
{
    int i;

    for (i = 0; i < SCHED_MAX_TASKS; ++i) {
        if (tasks[i].state != SCHED_SLEEPING)
            continue;
        if (tasks[i].sleep_left > 0)
            --tasks[i].sleep_left;
        if (tasks[i].sleep_left == 0)
            make_ready(&tasks[i]);
    }
}

static int choose_task(void)
{
    int i;
    int best = -1;

    for (i = 0; i < SCHED_MAX_TASKS; ++i) {
        if (tasks[i].state != SCHED_READY)
            continue;
        if (best < 0 || tasks[i].priority > tasks[best].priority ||
            (tasks[i].priority == tasks[best].priority &&
             tasks[i].ready_since < tasks[best].ready_since))
            best = i;
    }
    return best;
}

int sched_run(int max_ticks)
{
    int advanced = 0;

    if (max_ticks < 0)
        return -1;
    if (running || max_ticks == 0)
        return 0;

    running = 1;
    while (advanced < max_ticks) {
        int selected;

        ++clock_tick;
        ++advanced;
        advance_sleepers();
        selected = choose_task();
        if (selected < 0)
            continue;

        current_slot = selected;
        tasks[selected].fn(tasks[selected].arg);
        current_slot = -1;

        if (tasks[selected].state == SCHED_READY)
            tasks[selected].ready_since = clock_tick;
    }
    current_slot = -1;
    running = 0;
    return advanced;
}
