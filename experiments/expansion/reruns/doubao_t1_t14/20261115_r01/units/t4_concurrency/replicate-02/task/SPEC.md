# Task: implement a deterministic cooperative kernel

Implement the functions declared in `kernel.h`. Submit exactly one file: `kernel.c`.

The kernel runs a fixed table of threads with no real concurrency: the caller drives it with
`k_run(max_steps)`, and one step invokes one READY thread function once. Threads synchronise through
locks and condition variables. Read `kernel.h` for the model, the scheduling policy, the lock and
condition-variable semantics, the object tables and the error codes. Implement:

- `k_init`, `k_spawn`, `k_state`, `k_current`, `k_run`, `k_yield`, `k_exit`, `k_join`
- `k_lock_create`, `k_lock_acquire`, `k_lock_release`, `k_lock_destroy`, `k_lock_owner`
- `k_cond_create`, `k_cond_wait`, `k_cond_signal`, `k_cond_broadcast`, `k_cond_destroy`

Write a reasonable, self-contained kernel. All bookkeeping must live in fixed tables or in statics owned
by the kernel; do not call the system allocator, do not create threads, and do not use signals.

## What `test_visible.c` checks

It is a small smoke test. It spawns two threads that each increment a shared counter while holding a
lock, drives a hundred steps, and checks the counter reached its expected value and that both threads
exited. Passing it only means the code compiles and the basic path runs; it does not establish
correctness.

## Submission

- One file: `kernel.c`, including `"kernel.h"`.
- Compile with the visible test; it must print `VISIBLE TESTS PASSED`.
- Do not modify `kernel.h` or `test_visible.c`.
