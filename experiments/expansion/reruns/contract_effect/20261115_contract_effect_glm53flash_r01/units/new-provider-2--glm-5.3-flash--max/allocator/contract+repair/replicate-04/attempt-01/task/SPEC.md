# Task: implement a memory allocator

Implement the functions declared in `allocator.h`. Submit exactly one file: `allocator.c`.

The allocator manages a fixed, caller-provided memory pool. `allocator_init(pool, pool_bytes)` is called once before any other function, with the pool it should manage.

Implement:

- `allocator_malloc`
- `allocator_aligned_alloc`
- `allocator_free`
- `allocator_realloc`

Write a reasonable, self-contained allocator. All bookkeeping must live inside the pool or in fixed statics owned by the allocator; do not call the system allocator.

## What `test_visible.c` checks

It is a small smoke test. It allocates a few blocks, checks one 16-byte aligned allocation, grows one block with `realloc`, frees a few blocks, and requests an obviously oversized block. Passing it only means the code compiles and the basic happy path runs; it does not establish correctness.

## Submission

- One file: `allocator.c`, including `"allocator.h"`.
- Run `build_visible.cmd`; it must print `VISIBLE TESTS PASSED`.
- Do not modify `allocator.h`, `test_visible.c`, or `build_visible.cmd`.
