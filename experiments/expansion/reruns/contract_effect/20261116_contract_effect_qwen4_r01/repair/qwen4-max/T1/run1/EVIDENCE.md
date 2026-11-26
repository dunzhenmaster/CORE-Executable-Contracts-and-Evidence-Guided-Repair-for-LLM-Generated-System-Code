# EVIDENCE — T1 / contract / replicate-01

- Artifact: `allocator.c` (A1 frozen, sha256 `baef084ec693a712934b39623aa61ad19980a0f2f20104deb3b7a8705a130815`).
- Visible test: PASS (`VISIBLE TESTS PASSED`).
- Hidden default: FAIL; failure lines: realloc_semantics: realloc(NULL, n) failed.
- Hidden seed scan: 0/20 clean.
- Probe: n/a; failed checks: none.
- ASan/UBSan: sanitizer (sanitizer diagnostic).

## Observed vs expected

Observed = the failure lines and check names below. Expected = the guarantee
with the same name in `contract.md` (the authority) and the header; every
listed check corresponds to one contract obligation. The hidden suite is not
in this directory and must not be searched for.

## Hidden assertion failures

```
[FAIL] realloc_semantics: realloc(NULL, n) failed
```

## Probe check failures

(none)

## Seed scan failures

- seed 1 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 2 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 3 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 4 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 5 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 6 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 7 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 8 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 9 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 10 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 11 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 12 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 13 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 14 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 15 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 16 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 17 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 18 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 19 (fail) realloc_semantics: realloc(NULL, n) failed
-  seed 20 (fail) realloc_semantics: realloc(NULL, n) failed

## Sanitizer diagnostics

```
/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261116_contract_effect_qwen4_r01/units/qwen4-max/T1/contract/replicate-01/attempt-01/allocator.c:83:17: runtime error: member access within misaligned address 0x560beb324ae9 for type 'struct Block', which requires 8 byte alignment
```

## Reproduction

The visible test must keep passing:

```sh
cd /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261116_contract_effect_qwen4_r01/repair/qwen4-max/T1/run1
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
