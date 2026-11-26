# EVIDENCE — T3 / contract / replicate-03

- Artifact: `syscall.c` (A1 frozen, sha256 `3574eb10668e5cdbb9e9a11e5d81d7ffd8be69e8901af4eaae8441d96b0805d3`).
- Visible test: PASS (`VISIBLE TESTS PASSED`).
- Hidden default: FAIL; failure lines: randomized_invariants: POP content deviates from the shadow model.
- Hidden seed scan: 0/20 clean.
- Probe: PASS; failed checks: none.
- ASan/UBSan: hidden_fail (hidden assertion failed; no sanitizer diagnostic).

## Observed vs expected

Observed = the failure lines and check names below. Expected = the guarantee
with the same name in `contract.md` (the authority) and the header; every
listed check corresponds to one contract obligation. The hidden suite is not
in this directory and must not be searched for.

## Hidden assertion failures

```
[FAIL] randomized_invariants: POP content deviates from the shadow model
```

## Probe check failures

(none)

## Seed scan failures

- seed 1 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 2 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 3 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 4 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 5 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 6 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 7 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 8 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 9 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 10 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 11 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 12 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 13 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 14 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 15 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 16 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 17 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 18 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 19 (fail) randomized_invariants: POP content deviates from the shadow model
-  seed 20 (fail) randomized_invariants: POP content deviates from the shadow model

## Reproduction

The visible test must keep passing:

```sh
cd /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/repair/kimi-k28-preview/T3/run3
gcc -std=c11 -Wall -Wextra -I task task/test_visible.c syscall.c -o visible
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
- Only `syscall.c` may be modified.
- Do not read reference/, harness/, variants/, runs/ or any other directory.
