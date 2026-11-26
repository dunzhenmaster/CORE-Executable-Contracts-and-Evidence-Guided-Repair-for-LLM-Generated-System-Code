# Task: implement a small fixed-pool memory allocator

Implement the public API declared in `allocator.h`. Submit exactly one file: `allocator.c`.

## Goal

Build a correct memory allocator that manages a fixed, caller-provided pool. It must support allocation, aligned allocation, freeing, and resizing. Correctness here means the contract below, not just making `test_visible.c` pass.

## Contract and invariants

1. `allocator_init` resets all allocator state and records the pool. Do not allocate memory with the system allocator (`malloc`, `free`, `calloc`, etc.). All bookkeeping must live inside the pool or in a fixed-size static area owned by the allocator.
2. `allocator_malloc(size)` returns a pointer aligned to at least `sizeof(void*)` (8 bytes on 64-bit). It returns `NULL` if `size == 0` or the request cannot be satisfied.
3. `allocator_aligned_alloc(alignment, size)` returns a pointer aligned to `alignment`. `alignment` must be a power of two and a multiple of `sizeof(void*)`. It returns `NULL` if either argument is invalid or the request cannot be satisfied.
4. Two live (not yet freed) allocations must never have overlapping usable byte ranges `[ptr, ptr + size)`. Writing to one live block must not corrupt another.
5. `allocator_free(ptr)` frees a previously returned pointer. `allocator_free(NULL)` is a no-op.
6. `allocator_realloc(ptr, new_size)` preserves the first `min(old_size, new_size)` bytes. `allocator_realloc(NULL, size)` behaves like `allocator_malloc(size)`. `allocator_realloc(ptr, 0)` frees `ptr` and returns `NULL`. On failure it returns `NULL` and leaves the original block unchanged.
7. On out-of-memory, allocation functions must return `NULL` and must not corrupt existing live blocks.
8. Freed memory must be reusable, and adjacent free blocks must be merged (coalesced) so that their combined contiguous space can satisfy a single larger allocation.

## What `test_visible.c` checks

The visible suite is intentionally weak. It checks only: two small allocations, one aligned allocation at 16 bytes, one growing realloc that preserves a single byte, a few frees, and that an oversized allocation returns `NULL`.

Do not special-case these inputs. The hidden suite uses different sizes, alignments, patterns, and operation sequences.

## Submission

- One file: `allocator.c`.
- Include `"allocator.h"`.
- Compile check command: run `build_visible.cmd`. It must print `VISIBLE TESTS PASSED`.
- Do not modify `allocator.h`, `test_visible.c`, or `build_visible.cmd`.

## Non-goals for this version

- Thread safety is not required; the hidden suite is single-threaded.
- You are not required to return the same pointer for `realloc`; only the preserved bytes and no-overlap properties matter.
