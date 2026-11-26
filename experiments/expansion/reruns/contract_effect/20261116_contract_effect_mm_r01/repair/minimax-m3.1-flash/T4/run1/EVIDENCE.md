# EVIDENCE — T4 / contract / replicate-01

- Artifact: `kernel.c` (A1 frozen, sha256 `d41d091b21497b929df59a48f24858923a437fb89b8a5e13a0a93d219bf6a6a2`).
- Visible test: PASS (`VISIBLE TESTS PASSED`).
- Hidden default: FAIL; failure lines: deadlock_and_join: join error semantics were violated; randomized_invariants: not every randomized worker exited.
- Hidden seed scan: 0/20 clean.
- Probe: FAIL; failed checks: join_self_and_unknown_denied.
- ASan/UBSan: hidden_fail (hidden assertion failed; no sanitizer diagnostic).

## Observed vs expected

Observed = the failure lines and check names below. Expected = the guarantee
with the same name in `contract.md` (the authority) and the header; every
listed check corresponds to one contract obligation. The hidden suite is not
in this directory and must not be searched for.

## Hidden assertion failures

```
[FAIL] deadlock_and_join: join error semantics were violated
[FAIL] randomized_invariants: not every randomized worker exited
```

## Probe check failures

- `join_self_and_unknown_denied`

## Seed scan failures

- seed 1 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 2 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 3 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 4 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 5 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 6 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 7 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: a lock is owned by a thread that is neither READY nor BLOCKED
-  seed 8 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 9 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 10 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 11 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: a lock is owned by a thread that is neither READY nor BLOCKED
-  seed 12 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 13 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 14 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 15 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 16 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 17 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 18 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 19 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 20 (fail) deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited

## Reproduction

The visible test must keep passing:

```sh
cd /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01/repair/minimax-m3.1-flash/T4/run1
gcc -std=c11 -Wall -Wextra -I task task/test_visible.c kernel.c -o visible
./visible   # must print VISIBLE TESTS PASSED
```

Reproduce each named failure through the public API in the header; the contract
is the authority. The failure names and assertion text above are the observed
symptom; the expected behavior is the corresponding contract clause. For a
seed-only failure, replay the same API sequence with the scenario parameters
implied by the check name.

## Rules

- Fix the root cause; do not special-case the evidence inputs.
- Do not delete checks, fake values, or modify task/, contract.md, or tests.
- Only `kernel.c` may be modified.
- Do not read reference/, harness/, variants/, runs/ or any other directory.
