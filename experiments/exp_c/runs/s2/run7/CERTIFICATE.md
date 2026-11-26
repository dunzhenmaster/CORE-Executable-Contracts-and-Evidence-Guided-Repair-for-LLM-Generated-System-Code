# Certificate: replayable observations

This file is evidence, not a test suite. Every claim below names the
contract clause, the observed value and the expected value, and gives a
reproducer you can run. It does not contain the hidden suite.

## 1. Clause 3: alignment validation

```c
void *p = allocator_aligned_alloc(6, 64);
/* observed: non-NULL; expected: NULL (six is not a power of two) */
```

Alignments 3, 5, 6 and 12 are accepted; 20 and 24 are rejected; 1, 2 and 4 are
accepted (also invalid: below `sizeof(void*)`).

## 2. Clause 8: full coalescing

```c
/* pool = 256 KiB */
void *a = allocator_malloc(64 * 1024);
void *b = allocator_malloc(64 * 1024);
void *c = allocator_malloc(64 * 1024);
allocator_free(a); allocator_free(b); allocator_free(c);
void *e = allocator_malloc(192 * 1024 - 2048);
/* observed: NULL; expected: a block (the three freed chunks are one contiguous span) */
```

Note that freeing only b and c and asking for 128 KiB - 1024 *does* succeed; the
failure appears when the span includes the first chunk.

## 3. Clauses 4 and 6: crash in a mixed aligned sequence

```bash
gcc -std=c11 -O1 -g -I. certgen.c allocator.c -o certgen
./certgen 1
```

Observed: SIGSEGV immediately after `op226 free(541)` (exit status 139).
