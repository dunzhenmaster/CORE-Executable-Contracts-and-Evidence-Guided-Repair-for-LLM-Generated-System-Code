# Certificate: replayable observations

This file is evidence, not a test suite. Every claim below names the
contract clause, the observed value and the expected value, and gives a
reproducer you can run. It does not contain the hidden suite.

## 1. Clause 2: zero-size allocation

```c
void *p = allocator_malloc(0);
/* observed: non-NULL; expected: NULL */
void *q = allocator_realloc(NULL, 0);
/* observed: non-NULL; expected: NULL (clause 6 with clause 2) */
```
