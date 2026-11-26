# Certificate: replayable observations

This file is evidence, not a test suite. Every claim below names the
contract clause, the observed value and the expected value, and gives a
reproducer you can run. It does not contain the hidden suite.

## 1. Clause 3: alignment validation

Reproducer (six lines, no hidden suite involved):

```c
allocator_init(pool, sizeof pool);
void *p = allocator_aligned_alloc(6, 64);
/* observed: non-NULL (0x...020); expected: NULL (clause 3) */
```

Also observed on this artifact: alignments 1, 2 and 4 are accepted; alignment 12,
20 and 24 are rejected. Clause 3 requires a power of two that is a multiple of
`sizeof(void*)`, so 1, 2, 3, 4, 5, 6 are all refusals.

## 2. Clause 2: zero-size allocation

```c
void *p = allocator_malloc(0);
/* observed: non-NULL; expected: NULL */
void *q = allocator_realloc(NULL, 0);
/* observed: non-NULL; expected: NULL (clause 6 with clause 2) */
```
