# SEALED — untouched audit

- Source: `experiments/exp_c/audit/audit.c`
- SHA-256: `fd53ae5a992ef41032398865dbefd1429d96e3d4c0065da1a9518e4254f98140`
- Sealed at: 2026-10-29T07:47:03Z (before any Experiment C repair artifact existed)
- Compile: `gcc -std=c11 -O1 -g -I<task> audit.c <allocator.c> -o audit`
- Run: `./audit` (each test forks; 10 s per-test alarm)

This source is never copied into a repair agent's directory and is not mentioned in
the S1 or S2 evidence. After the seal, the only permitted change is a compile fix that
does not alter any test's semantics; any such change requires re-sealing before the
first repair run.

Contents at seal time: 18 tests (valid alignment sweep; invalid power-of-two sweep;
sub-word alignment sweep; malloc(0); zero realloc semantics; free(NULL); realloc(NULL,n);
realloc preservation; failed-realloc atomicity; coalescing in four free orders; coalescing
across aligned blocks; OOM with canaries; re-init; randomized mixed sequences with seeds
1001, 1002, 1003, 1007, 1009).

Baseline profile (originals, at seal time) is in `baseline_audit.csv`. All six originals
fail `align_invalid_word`; five fail `align_invalid_pow2`; all fail `zero_malloc`; all fail
`zero_realloc`; run4/6/7 fail randomized overlap/content/crash tests. The source hash above
is the sealed version; a count correction in this file does not change the source.
