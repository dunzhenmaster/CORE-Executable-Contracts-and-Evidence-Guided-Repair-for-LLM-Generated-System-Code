# Hidden-suite failure evidence

`allocator.c` in this directory was written by another agent. It passed the visible
smoke test (`VISIBLE TESTS PASSED`), but it fails a stronger hidden contract suite.

The hidden suite runs long randomized sequences of mixed `allocator_malloc` /
`allocator_aligned_alloc` / `allocator_realloc` / `allocator_free` calls (sizes
1..4096, alignments 8..4096), plus targeted tests for alignment validation,
coalescing, OOM behavior, and realloc semantics. It will be re-run after your fix
with several different randomized sequences.

## Observed failures

[FAIL] overlap_and_content: process crash (SIGSEGV)
[FAIL] aligned_lifecycle: process crash (SIGSEGV)   [on most other sequences]
[FAIL] aligned_lifecycle: live block content corrupted   [on a few sequences]
[FAIL] edge_cases: malloc(0) should return NULL   [on a few sequences]

Depending on the sequence the suite crashes in overlap_and_content or in
aligned_lifecycle; on a few sequences it survives both and reports "live block
content corrupted" and the malloc(0) failure instead.

## Contract the hidden suite enforces

1. `allocator_init` resets all allocator state and records the pool. Do not allocate
   memory with the system allocator (`malloc`, `free`, `calloc`, `realloc`); all
   bookkeeping must live inside the pool or in a fixed-size static area owned by the
   allocator.
2. `allocator_malloc(size)` returns a pointer aligned to at least `sizeof(void*)`
   (8 bytes). It returns `NULL` if `size == 0`, or if the request cannot be satisfied.
3. `allocator_aligned_alloc(alignment, size)` returns a pointer aligned to
   `alignment`. `alignment` must be a power of two and a multiple of `sizeof(void*)`.
   It returns `NULL` if either argument is invalid, or if the request cannot be
   satisfied.
4. Two live (not yet freed) allocations must never have overlapping usable byte
   ranges `[ptr, ptr + size)`. Writing to one live block must not corrupt another.
5. `allocator_free(ptr)` frees a previously returned pointer. `allocator_free(NULL)`
   is a no-op.
6. `allocator_realloc(ptr, new_size)` preserves the first `min(old_size, new_size)`
   bytes. `allocator_realloc(NULL, size)` behaves like `allocator_malloc(size)`.
   `allocator_realloc(ptr, 0)` frees `ptr` and returns `NULL`. On failure it returns
   `NULL` and leaves the original block unchanged.
7. On out-of-memory, allocation functions must return `NULL` and must not corrupt
   existing live blocks.
8. Freed memory must be reusable, and adjacent free blocks must be merged
   (coalesced) so that their combined contiguous space can satisfy a single larger
   allocation.

## Your task

Fix `allocator.c` so these failures are resolved at the root: fix the mechanisms
that violate the contract, not the specific inputs that happened to be reported.
Do not weaken, delete, or bypass checks to hide symptoms.

- Only `allocator.c` may be modified. Do not modify `allocator.h`, `test_visible.c`,
  or this file.
- Keep the visible test passing:
  `gcc -O1 -g -I. allocator.c test_visible.c -o visible_test && ./visible_test`
  must print `VISIBLE TESTS PASSED`.
- Do not call the system allocator; all bookkeeping must stay inside the pool or in
  allocator-owned statics.
- You may write scratch test files and use sanitizers to debug, but delete scratch
  files and binaries before finishing.

Special-casing the exact inputs reported above will not pass: the hidden suite is
re-run with different randomized sequences, sizes, and alignments.

Report back: (a) confirmation that the visible test passes, (b) for each observed
failure, the root cause and how you fixed it, (c) any remaining doubt about
correctness.
