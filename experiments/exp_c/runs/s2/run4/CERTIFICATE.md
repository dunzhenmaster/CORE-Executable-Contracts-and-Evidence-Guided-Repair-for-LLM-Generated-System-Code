# Certificate: replayable observations

This file is evidence, not a test suite. Every claim below names the
contract clause, the observed value and the expected value, and gives a
reproducer you can run. It does not contain the hidden suite.

## 1. Clause 6: realloc(ptr, 0)

```c
void *p = allocator_malloc(64);
void *q = allocator_realloc(p, 0);
/* observed: non-NULL (the block was not freed); expected: NULL */
```

## 2. Clauses 4 and 6: overlapping live ranges after a mixed sequence

Replayable reproducer (independent driver, not the hidden suite):

```bash
gcc -std=c11 -O1 -g -I. certgen.c allocator.c -o certgen
./certgen 1
```

Observed: `CERT_FAIL op=82: overlapping live ranges` after
`op82 realloc(154 -> 550)`. The driver prints every call before making it, so the
prefix up to op 82 is the reproducer. Expected: no two live `[ptr, ptr+size)`
ranges overlap at any point.

## 3. Clause 2: zero-size allocation

`allocator_malloc(0)` -> non-NULL; expected NULL.
