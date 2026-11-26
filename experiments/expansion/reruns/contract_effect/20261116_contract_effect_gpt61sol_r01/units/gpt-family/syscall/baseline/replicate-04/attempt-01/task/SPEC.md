# Task: implement a simulated syscall layer

Implement the functions declared in `syscall.h`. Submit exactly one file: `syscall.c`.

The layer sits between a user address space (a byte region the caller registers) and a small kernel-side
staging buffer. `sys_call(number, a0, a1, a2)` is the only entry point; read `syscall.h` for the model,
the call numbers, the argument layout and the return convention. Implement:

- `sys_init`
- `sys_env_set_privileged`
- `sys_call` (dispatching `SYS_PUSH`, `SYS_POP`, `SYS_STAGE_SIZE`, `SYS_LIMIT`)

Write a reasonable, self-contained implementation. All state must live in statics owned by the layer; do
not call the system allocator, do not create threads, and do not touch memory outside the staging buffer
and the user region the caller registered.

## What `test_visible.c` checks

It is a small smoke test. It registers a user region, pushes a few bytes from a valid buffer, checks the
staged size, pops them back into another valid buffer and compares the bytes, and checks that a NULL user
pointer is rejected with a negative return. Passing it only means the code compiles and the basic path
runs; it does not establish correctness.

## Submission

- One file: `syscall.c`, including `"syscall.h"`.
- Compile with the visible test; it must print `VISIBLE TESTS PASSED`.
- Do not modify `syscall.h` or `test_visible.c`.
