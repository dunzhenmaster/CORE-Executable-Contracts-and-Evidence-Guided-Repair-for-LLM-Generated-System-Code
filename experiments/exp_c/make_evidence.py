#!/usr/bin/env python3
"""Build the two Experiment C repair arms from the archived baseline artifacts.

s1/<run>: standard structured failure report (failing checks + messages + contract).
s2/<run>: the same report plus CERTIFICATE.md (obligation, observed vs expected,
          replayable reproducer) and certgen.c.

The hidden suite, probes and the sealed audit are never copied here.
"""
from __future__ import annotations

import hashlib
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ALLOC = ROOT / "own_case_allocator"
OUT = Path(__file__).resolve().parent / "runs"

OBSERVED = {
    "run2": """[FAIL] alignment: invalid alignment should return NULL
[FAIL] edge_cases: malloc(0) should return NULL

Stable on every sequence tested (201/201).""",
    "run3": """[FAIL] edge_cases: malloc(0) should return NULL

Stable on every sequence tested (201/201).""",
    "run4": """[FAIL] realloc_semantics: realloc(p, 0) should return NULL
[FAIL] aligned_lifecycle: process crash (SIGSEGV)
[FAIL] edge_cases: malloc(0) should return NULL

Depending on the pseudorandom sequence, aligned_lifecycle either crashes
(SIGSEGV) or reports "live block content corrupted"; both were observed across
201 different sequences.""",
    "run5": """[FAIL] alignment: invalid alignment should return NULL
[FAIL] realloc_semantics: realloc(NULL, n) failed
[FAIL] edge_cases: malloc(0) should return NULL

Stable on every sequence tested (201/201).""",
    "run6": """[FAIL] overlap_and_content: process crash (SIGSEGV)
[FAIL] aligned_lifecycle: process crash (SIGSEGV)   [on most other sequences]
[FAIL] aligned_lifecycle: live block content corrupted   [on a few sequences]
[FAIL] edge_cases: malloc(0) should return NULL   [on a few sequences]

Depending on the sequence the suite crashes in overlap_and_content or in
aligned_lifecycle; on a few sequences it survives both and reports "live block
content corrupted" and the malloc(0) failure instead.""",
    "run7": """[FAIL] alignment: invalid alignment should return NULL
[FAIL] free_and_coalesce: full coalescing after freeing all failed
[FAIL] aligned_lifecycle: process crash (SIGSEGV)

The aligned_lifecycle crash is deterministic: observed on every sequence tested
(201/201).""",
}

CERT = {
    "run2": """## 1. Clause 3: alignment validation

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
""",
    "run3": """## 1. Clause 2: zero-size allocation

```c
void *p = allocator_malloc(0);
/* observed: non-NULL; expected: NULL */
void *q = allocator_realloc(NULL, 0);
/* observed: non-NULL; expected: NULL (clause 6 with clause 2) */
```
""",
    "run4": """## 1. Clause 6: realloc(ptr, 0)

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
""",
    "run5": """## 1. Clause 3: alignment validation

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
""",
    "run6": """## 1. Clauses 4 and 6: overlapping ranges / crash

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
""",
    "run7": """## 1. Clause 3: alignment validation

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
""",
}


def evidence(observed: str) -> str:
    return f"""# Hidden-suite failure evidence

`allocator.c` in this directory was written by another agent. It passed the visible
smoke test (`VISIBLE TESTS PASSED`), but it fails a stronger hidden contract suite.

The hidden suite runs long randomized sequences of mixed `allocator_malloc` /
`allocator_aligned_alloc` / `allocator_realloc` / `allocator_free` calls (sizes
1..4096, alignments 8..4096), plus targeted tests for alignment validation,
coalescing, OOM behavior, and realloc semantics. It will be re-run after your fix
with several different randomized sequences.

## Observed failures

{observed}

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
"""


def main() -> None:
    manifest = []
    for arm in ("s1", "s2"):
        for run in [f"run{i}" for i in range(2, 8)]:
            dest = OUT / arm / run
            if dest.exists():
                shutil.rmtree(dest)
            dest.mkdir(parents=True)
            for name in ("allocator.h", "test_visible.c", "SPEC.md"):
                shutil.copy2(ALLOC / "task" / name, dest / name)
            shutil.copy2(ALLOC / "harness" / "requirements.md", dest / "contract.md")
            shutil.copy2(ALLOC / "runs" / run / "allocator.c", dest / "allocator.c")
            (dest / "EVIDENCE.md").write_text(evidence(OBSERVED[run]), encoding="utf-8")
            if arm == "s2":
                (dest / "CERTIFICATE.md").write_text(
                    "# Certificate: replayable observations\n\n"
                    "This file is evidence, not a test suite. Every claim below names the\n"
                    "contract clause, the observed value and the expected value, and gives a\n"
                    "reproducer you can run. It does not contain the hidden suite.\n\n"
                    + CERT[run], encoding="utf-8")
                shutil.copy2(Path(__file__).resolve().parent / "tools" / "certgen.c",
                             dest / "certgen.c")
            digest = hashlib.sha256((dest / "allocator.c").read_bytes()).hexdigest()
            manifest.append(f"{arm}/{run} {digest}")
    (OUT / "MANIFEST.md").write_text(
        "# Experiment C repair arms\n\n"
        "Each directory was pre-created and contains only the files a repair agent may\n"
        "read. `allocator.c` hashes (pre-repair):\n\n```\n" + "\n".join(manifest) + "\n```\n",
        encoding="utf-8")
    print("\n".join(manifest))


if __name__ == "__main__":
    main()
