# Task: implement a small deterministic priority scheduler

Implement the functions declared in `scheduler.h`. Submit exactly one file: `scheduler.c`.

The scheduler runs a fixed table of tasks (no OS threads, no signals). The caller drives it with
`sched_run(max_ticks)`: one call executes one scheduling tick, and one tick invokes exactly one task
function once. Read the comments in `scheduler.h` for the model and the policy (selection order,
sleep/wake semantics, exit). Implement:

- `sched_init`
- `sched_spawn`
- `sched_state`
- `sched_current`
- `sched_sleep`
- `sched_wake`
- `sched_exit`
- `sched_run`

Write a reasonable, self-contained scheduler. All bookkeeping must live in the fixed task table or in
statics owned by the scheduler; do not call the system allocator or create threads.

## What `test_visible.c` checks

It is a small smoke test. It spawns three tasks, drives a dozen ticks, and checks the happy path: the
tasks were created, the driver ran some ticks, each task was invoked at least once, and an exited task
reports the zombie state. Passing it only means the code compiles and the basic path runs; it does not
establish correctness.

## Submission

- One file: `scheduler.c`, including `"scheduler.h"`.
- Compile with the visible test; it must print `VISIBLE TESTS PASSED`.
- Do not modify `scheduler.h` or `test_visible.c`.
