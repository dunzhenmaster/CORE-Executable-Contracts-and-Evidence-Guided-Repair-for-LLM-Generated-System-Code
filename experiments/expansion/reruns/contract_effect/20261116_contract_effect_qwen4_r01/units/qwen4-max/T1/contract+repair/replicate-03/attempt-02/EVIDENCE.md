# EVIDENCE — T1 / contract / replicate-03

- Artifact: `allocator.c` (A1 frozen, sha256 `f6e07bf760ce46a6161872ec5d6f66a89d14bcd4d40a63f206f1e47576968fec`).
- Visible test: PASS (`VISIBLE TESTS PASSED`).
- Hidden default: FAIL; failure lines: alignment: aligned_alloc misaligned pointer.
- Hidden seed scan: 0/20 clean.
- Probe: n/a; failed checks: none.
- ASan/UBSan: hidden_fail (hidden assertion failed; no sanitizer diagnostic).

## Observed vs expected

Observed = the failure lines and check names below. Expected = the guarantee
with the same name in `contract.md` (the authority) and the header; every
listed check corresponds to one contract obligation. The hidden suite is not
in this directory and must not be searched for.

## Hidden assertion failures

```
[FAIL] alignment: aligned_alloc misaligned pointer
```

## Probe check failures

(none)

## Seed scan failures

- seed 1 (fail) alignment: aligned_alloc misaligned pointer
-  seed 2 (fail) alignment: aligned_alloc misaligned pointer
-  seed 3 (fail) alignment: aligned_alloc misaligned pointer
-  seed 4 (fail) alignment: aligned_alloc misaligned pointer
-  seed 5 (fail) alignment: aligned_alloc misaligned pointer
-  seed 6 (fail) alignment: aligned_alloc misaligned pointer
-  seed 7 (fail) alignment: aligned_alloc misaligned pointer
-  seed 8 (fail) alignment: aligned_alloc misaligned pointer
-  seed 9 (fail) alignment: aligned_alloc misaligned pointer
-  seed 10 (fail) alignment: aligned_alloc misaligned pointer
-  seed 11 (fail) alignment: aligned_alloc misaligned pointer
-  seed 12 (fail) alignment: aligned_alloc misaligned pointer
-  seed 13 (fail) alignment: aligned_alloc misaligned pointer
-  seed 14 (fail) alignment: aligned_alloc misaligned pointer
-  seed 15 (fail) alignment: aligned_alloc misaligned pointer
-  seed 16 (fail) alignment: aligned_alloc misaligned pointer
-  seed 17 (fail) alignment: aligned_alloc misaligned pointer
-  seed 18 (fail) alignment: aligned_alloc misaligned pointer
-  seed 19 (fail) alignment: aligned_alloc misaligned pointer
-  seed 20 (fail) alignment: aligned_alloc misaligned pointer

## Reproduction

The visible test must keep passing:

```sh
cd /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261116_contract_effect_qwen4_r01/repair/qwen4-max/T1/run3
gcc -std=c11 -Wall -Wextra -I task task/test_visible.c allocator.c -o visible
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
- Only `allocator.c` may be modified.
- Do not read reference/, harness/, variants/, runs/ or any other directory.
