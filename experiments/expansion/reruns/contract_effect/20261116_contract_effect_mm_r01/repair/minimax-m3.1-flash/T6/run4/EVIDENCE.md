# EVIDENCE — T6 / contract / replicate-04

- Artifact: `capability.c` (A1 frozen, sha256 `14a2d93694dcf28ed0282ea782ffcc0d220cc96129698af1fc67dd39b8d7c7f5`).
- Visible test: PASS (`VISIBLE TESTS PASSED`).
- Hidden default: FAIL; failure lines: destroy_invalidates_handles: a destroyed blob's handle in another task became usable again.
- Hidden seed scan: 0/20 clean.
- Probe: FAIL; failed checks: destroyed_handles_other_task_still_invalid_after_reuse; destroyed_handle_cannot_be_granted_after_reuse.
- ASan/UBSan: hidden_fail (hidden assertion failed; no sanitizer diagnostic).

## Observed vs expected

Observed = the failure lines and check names below. Expected = the guarantee
with the same name in `contract.md` (the authority) and the header; every
listed check corresponds to one contract obligation. The hidden suite is not
in this directory and must not be searched for.

## Hidden assertion failures

```
[FAIL] destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
```

## Probe check failures

- `destroyed_handles_other_task_still_invalid_after_reuse`
- ` destroyed_handle_cannot_be_granted_after_reuse`

## Seed scan failures

- seed 1 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 2 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 3 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 4 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 5 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 6 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 7 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 8 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 9 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 10 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 11 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 12 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 13 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 14 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 15 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 16 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 17 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 18 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 19 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
-  seed 20 (fail) destroy_invalidates_handles: a destroyed blob's handle in another task became usable again

## Reproduction

The visible test must keep passing:

```sh
cd /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01/repair/minimax-m3.1-flash/T6/run4
gcc -std=c11 -Wall -Wextra -I task task/test_visible.c capability.c -o visible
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
- Only `capability.c` may be modified.
- Do not read reference/, harness/, variants/, runs/ or any other directory.
