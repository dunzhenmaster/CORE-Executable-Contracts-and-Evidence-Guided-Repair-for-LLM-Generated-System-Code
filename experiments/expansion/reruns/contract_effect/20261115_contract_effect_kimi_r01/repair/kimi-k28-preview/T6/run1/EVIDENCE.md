# EVIDENCE — T6 / contract / replicate-01

- Artifact: `capability.c` (A1 frozen, sha256 `d7a59e9aec2c833a30ea9ecdaecd7d4b799968a579968769f7f48ba69ed85f26`).
- Visible test: PASS (`VISIBLE TESTS PASSED`).
- Hidden default: FAIL; failure lines: rights_are_enforced: a handle that belongs to another task was accepted in b; revocation_cascades: C's capability survived although it derives transitively from the revoked one.
- Hidden seed scan: 0/20 clean.
- Probe: FAIL; failed checks: other_task_handle_is_not_valid_here; granted_handle_is_not_usable_by_the_caller; grandchild_invalidated_transitively; revoke_of_an_invalidated_capability_denied.
- ASan/UBSan: hidden_fail (hidden assertion failed; no sanitizer diagnostic).

## Observed vs expected

Observed = the failure lines and check names below. Expected = the guarantee
with the same name in `contract.md` (the authority) and the header; every
listed check corresponds to one contract obligation. The hidden suite is not
in this directory and must not be searched for.

## Hidden assertion failures

```
[FAIL] rights_are_enforced: a handle that belongs to another task was accepted in b
[FAIL] revocation_cascades: C's capability survived although it derives transitively from the revoked one
```

## Probe check failures

- `other_task_handle_is_not_valid_here`
- ` granted_handle_is_not_usable_by_the_caller`
- ` grandchild_invalidated_transitively`
- ` revoke_of_an_invalidated_capability_denied`

## Seed scan failures

- seed 1 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 2 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 3 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 4 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 5 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 6 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 7 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 8 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 9 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 10 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 11 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 12 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 13 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 14 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 15 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 16 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 17 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 18 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 19 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one
-  seed 20 (fail) rights_are_enforced: a handle that belongs to another task was accepted in b
-  revocation_cascades: C's capability survived although it derives transitively from the revoked one

## Reproduction

The visible test must keep passing:

```sh
cd /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/repair/kimi-k28-preview/T6/run1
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
