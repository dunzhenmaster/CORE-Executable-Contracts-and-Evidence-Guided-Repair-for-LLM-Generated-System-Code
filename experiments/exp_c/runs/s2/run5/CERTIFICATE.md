# Certificate: replayable observations

This file is evidence, not a test suite. Every claim below names the
contract clause, the observed value and the expected value, and gives a
reproducer you can run. It does not contain the hidden suite.

## 1. Clause 3: alignment validation

```c
void *p = allocator_aligned_alloc(6, 64);
/* observed: non-NULL; expected: NULL (six is not a power of two) */
```

This artifact accepts every invalid alignment tested: 1, 2, 3, 4, 5, 6, 12, 20, 24.

## 2. Clause 6: realloc(NULL, n) after a grow/shrink sequence

```c
void *p = allocator_malloc(64);
void *q = allocator_realloc(p, 128);   /* succeeds */
void *r = allocator_realloc(q, 32);    /* succeeds */
void *s = allocator_realloc(NULL, 64); /* observed: NULL; expected: a 64-byte block */
```

The same call on a fresh allocator succeeds, so the failure depends on the state
left by the grow/shrink pair.

## 3. Clause 2: zero-size allocation

`allocator_malloc(0)` -> non-NULL; expected NULL.
