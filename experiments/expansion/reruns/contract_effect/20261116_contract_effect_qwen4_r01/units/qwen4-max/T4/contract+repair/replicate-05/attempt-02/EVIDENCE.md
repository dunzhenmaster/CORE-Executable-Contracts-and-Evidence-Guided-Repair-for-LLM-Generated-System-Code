# EVIDENCE — T4 / contract / replicate-05

- Artifact: `kernel.c` (A1 frozen, sha256 `c8fcb00f4c7d83f67f1328a907a68c0b8d17e0453f0b98d86611ad5efa7d229e`).
- Visible test: PASS (`VISIBLE TESTS PASSED`).
- Hidden default: FAIL; failure lines: deadlock_and_join: join error semantics were violated.
- Hidden seed scan: 0/20 clean.
- Probe: FAIL; failed checks: release_without_owner_denied; join_self_and_unknown_denied.
- ASan/UBSan: hidden_fail (hidden assertion failed; no sanitizer diagnostic).

## Observed vs expected

Observed = the failure lines and check names below. Expected = the guarantee
with the same name in `contract.md` (the authority) and the header; every
listed check corresponds to one contract obligation. The hidden suite is not
in this directory and must not be searched for.

## Hidden assertion failures

```
[FAIL] deadlock_and_join: join error semantics were violated
```

## Probe check failures

- `release_without_owner_denied`
- ` join_self_and_unknown_denied`

## Seed scan failures

- seed 1 (fail) deadlock_and_join: join error semantics were violated
-  seed 2 (fail) deadlock_and_join: join error semantics were violated
-  seed 3 (fail) deadlock_and_join: join error semantics were violated
-  seed 4 (fail) deadlock_and_join: join error semantics were violated
-  seed 5 (fail) deadlock_and_join: join error semantics were violated
-  seed 6 (fail) deadlock_and_join: join error semantics were violated
-  seed 7 (fail) deadlock_and_join: join error semantics were violated
-  seed 8 (fail) deadlock_and_join: join error semantics were violated
-  seed 9 (fail) deadlock_and_join: join error semantics were violated
-  seed 10 (fail) deadlock_and_join: join error semantics were violated
-  seed 11 (fail) deadlock_and_join: join error semantics were violated
-  seed 12 (fail) deadlock_and_join: join error semantics were violated
-  seed 13 (fail) deadlock_and_join: join error semantics were violated
-  seed 14 (fail) deadlock_and_join: join error semantics were violated
-  seed 15 (fail) deadlock_and_join: join error semantics were violated
-  seed 16 (fail) deadlock_and_join: join error semantics were violated
-  seed 17 (fail) deadlock_and_join: join error semantics were violated
-  seed 18 (fail) deadlock_and_join: join error semantics were violated
-  seed 19 (fail) deadlock_and_join: join error semantics were violated
-  seed 20 (fail) deadlock_and_join: join error semantics were violated

## Reproduction

The visible test must keep passing:

```sh
cd /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261116_contract_effect_qwen4_r01/repair/qwen4-max/T4/run5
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
