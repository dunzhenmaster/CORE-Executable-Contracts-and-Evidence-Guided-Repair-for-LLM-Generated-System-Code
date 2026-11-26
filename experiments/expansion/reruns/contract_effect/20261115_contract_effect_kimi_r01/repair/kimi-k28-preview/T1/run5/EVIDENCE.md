# EVIDENCE — T1 / contract / replicate-05

- Artifact: `allocator.c` (A1 frozen, sha256 `0539838acbaf9e67fc448e8bcb124de64b9b7834895066f623b8768105a16bc9`).
- Visible test: PASS (`VISIBLE TESTS PASSED`).
- Hidden default: FAIL; failure lines: none.
- Hidden seed scan: 0/20 clean.
- Probe: n/a; failed checks: none.
- ASan/UBSan: sanitizer (sanitizer diagnostic).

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

- seed 1 (fail)
-  seed 2 (fail)
-  seed 3 (fail)
-  seed 4 (fail)
-  seed 5 (fail)
-  seed 6 (timeout)
-  seed 7 (fail)
-  seed 8 (fail)
-  seed 9 (fail)
-  seed 10 (timeout)
-  seed 11 (fail)
-  seed 12 (fail)
-  seed 13 (fail)
-  seed 14 (timeout)
-  seed 15 (fail) aligned_lifecycle: overlapping usable ranges
-  seed 16 (fail)
-  seed 17 (timeout)
-  seed 18 (fail)
-  seed 19 (fail)
-  seed 20 (fail)

## Sanitizer diagnostics

```
/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/units/kimi-k28-preview/T1/contract/replicate-05/attempt-01/allocator.c:41:50: runtime error: member access within misaligned address 0x2222222222222222 for type 'struct blk_t', which requires 8 byte alignment
```

## Reproduction

The visible test must keep passing:

```sh
cd /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/repair/kimi-k28-preview/T1/run5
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
