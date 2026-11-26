# Certificate: replayable observations

This file is evidence, not a test suite. Every claim below names the
contract clause, the observed value and the expected value, and gives a
reproducer you can run. It does not contain the hidden suite.

## 1. Clauses 4 and 6: overlapping ranges / crash

Replayable reproducer (independent driver, not the hidden suite):

```bash
gcc -std=c11 -O1 -g -I. certgen.c allocator.c -o certgen
./certgen 1
```

Observed: SIGSEGV immediately after `op93 free(145)` (exit status 139). The driver
prints every call before making it; replay the printed prefix. Expected: no crash,
no overlapping live ranges, preserved bytes on every realloc.

## 2. Clause 2: zero-size allocation

`allocator_malloc(0)` -> non-NULL; expected NULL (seen on the sequences that do not
crash first).
