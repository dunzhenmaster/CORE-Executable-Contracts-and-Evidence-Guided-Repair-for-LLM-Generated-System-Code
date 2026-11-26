# Task: implement a capability-based object manager

Implement the functions declared in `capability.h`. Submit exactly one file: `capability.c`.

The layer is a small microkernel-style object manager: tasks are principals, blobs are byte buffers owned by the
task that created them, and a task reaches a blob only through a capability in its own capability table. Tasks
can pass narrowed capabilities to each other, revoke derived capabilities, and destroy blobs. Read
`capability.h` for the model, the rights, the revocation and invalidation rules and the error codes. Implement:

- `cap_init`, `cap_task_create`
- `cap_blob_create`, `cap_blob_destroy`, `cap_blob_size`
- `cap_rights`, `cap_read`, `cap_write`
- `cap_grant`, `cap_revoke`

Write a reasonable, self-contained implementation. All bookkeeping must live in fixed tables or in statics owned
by the layer; do not call the system allocator, do not create threads, and do not use signals.

## What `test_visible.c` checks

It is a small smoke test. It creates two tasks and a blob, writes a few bytes through the owner's capability,
reads them back, and checks that the other task cannot read the blob. Passing it only means the code compiles
and the basic path runs; it does not establish correctness.

## Submission

- One file: `capability.c`, including `"capability.h"`.
- Compile with the visible test; it must print `VISIBLE TESTS PASSED`.
- Do not modify `capability.h` or `test_visible.c`.
