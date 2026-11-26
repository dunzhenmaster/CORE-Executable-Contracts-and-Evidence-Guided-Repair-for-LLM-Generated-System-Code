# Task: implement a weakly ordered machine with mailboxes

Implement the functions declared in `wmem.h`. Submit exactly one file: `wmem.c`.

The layer is a deterministic model of a small multiprocessor: a few cores, a flat word array, a per-core store
buffer, an interconnect that may publish buffered stores in any order, and four mailboxes that cores use to hand
messages to each other. The driver calls one core at a time, so every run is reproducible. Read `wmem.h` for the
store buffer model, the mailbox layout, the ordering guarantees and the error codes. Implement:

- `wm_init`
- `wm_store`, `wm_load`, `wm_fence`, `wm_publish`, `wm_mem`
- `wm_send`, `wm_recv`

Write a reasonable, self-contained implementation. All bookkeeping must live in fixed tables or in statics owned
by the layer; do not call the system allocator, do not create threads, and do not use signals.

## What `test_visible.c` checks

It is a small smoke test. It stores a few values on one core, fences, reads them back, and sends one message from
that core to a mailbox and receives it on the same core. Passing it only means the code compiles and the basic
path runs; it does not establish correctness.

## Submission

- One file: `wmem.c`, including `"wmem.h"`.
- Compile with the visible test; it must print `VISIBLE TESTS PASSED`.
- Do not modify `wmem.h` or `test_visible.c`.
