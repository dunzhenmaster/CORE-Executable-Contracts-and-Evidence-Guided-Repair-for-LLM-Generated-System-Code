# EVIDENCE — T1 / contract / replicate-05

- Artifact: `allocator.c` (A1 frozen, sha256 `470b6842684e88d48e6253738385ffee8cc36f5948e35279d2e7ba1617267e76`).
- Visible test: PASS (`VISIBLE TESTS PASSED`).
- Hidden default: FAIL; failure lines: none.
- Hidden seed scan: 0/20 clean.
- Probe: n/a; failed checks: none.
- ASan/UBSan: hidden_fail (hidden assertion failed; no sanitizer diagnostic).

## Observed vs expected

Observed = the failure lines and check names below. Expected = the guarantee
with the same name in `contract.md` (the authority) and the header; every
listed check corresponds to one contract obligation. The hidden suite is not
in this directory and must not be searched for.

## Hidden assertion failures

(no `[FAIL]` line captured; see seed scan / sanitizer below)

## Probe check failures

(none)

## Seed scan failures

- seed 1 (fail) alignment: aligned_alloc misaligned pointer
-  aligned_lifecycle: live block content corrupted
-  seed 2 (fail) alignment: aligned_alloc misaligned pointer
-  aligned_lifecycle: live block content corrupted
-  seed 3 (fail) alignment: aligned_alloc misaligned pointer
-  aligned_lifecycle: live block content corrupted
-  seed 4 (fail) alignment: aligned_alloc misaligned pointer
-  aligned_lifecycle: live block content corrupted
-  seed 5 (fail) alignment: aligned_alloc misaligned pointer
-  aligned_lifecycle: live block content corrupted
-  seed 6 (fail) alignment: aligned_alloc misaligned pointer
-  aligned_lifecycle: live block content corrupted
-  seed 7 (fail)
-  seed 8 (fail) alignment: aligned_alloc misaligned pointer
-  aligned_lifecycle: live block content corrupted
-  seed 9 (fail) alignment: aligned_alloc misaligned pointer
-  aligned_lifecycle: live block content corrupted
-  seed 10 (fail) alignment: aligned_alloc misaligned pointer
-  aligned_lifecycle: live block content corrupted
-  seed 11 (fail) alignment: aligned_alloc misaligned pointer
-  aligned_lifecycle: live block content corrupted
-  seed 12 (fail)
-  seed 13 (fail) alignment: aligned_alloc misaligned pointer
-  aligned_lifecycle: live block content corrupted
-  seed 14 (fail) alignment: aligned_alloc misaligned pointer
-  aligned_lifecycle: live block content corrupted
-  seed 15 (fail) alignment: aligned_alloc misaligned pointer
-  aligned_lifecycle: live block content corrupted
-  seed 16 (fail) alignment: aligned_alloc misaligned pointer
-  aligned_lifecycle: live block content corrupted
-  seed 17 (timeout)
-  seed 18 (fail) alignment: aligned_alloc misaligned pointer
-  aligned_lifecycle: live block content corrupted
-  seed 19 (fail) alignment: aligned_alloc misaligned pointer
-  aligned_lifecycle: overlapping usable ranges
-  seed 20 (fail) alignment: aligned_alloc misaligned pointer
-  aligned_lifecycle: live block content corrupted

## Reproduction

The visible test must keep passing:

```sh
cd /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261116_contract_effect_qwen4_r01/repair/qwen4-max/T1/run5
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
