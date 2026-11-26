# EVIDENCE — T4 / contract / replicate-01

- Artifact: `kernel.c` (A1 frozen, sha256 `21aadc8b95997b2898adef94388bddc883d1899265eba54af21e27ac9c581420`).
- Visible test: PASS (`VISIBLE TESTS PASSED`).
- Hidden default: FAIL; failure lines: none.
- Hidden seed scan: 0/20 clean.
- Probe: FAIL; failed checks: join_self_and_unknown_denied.
- ASan/UBSan: sanitizer (sanitizer diagnostic).

## Observed vs expected

Observed = the failure lines and check names below. Expected = the guarantee
with the same name in `contract.md` (the authority) and the header; every
listed check corresponds to one contract obligation. The hidden suite is not
in this directory and must not be searched for.

## Hidden assertion failures

(no `[FAIL]` line captured; see seed scan / sanitizer below)

## Probe check failures

- `join_self_and_unknown_denied`

## Seed scan failures

- seed 1 (fail) lock_fifo_handoff_and_no_barging: the late thread did not queue on the held lock
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 2 (fail) lock_fifo_handoff_and_no_barging: the late thread did not queue on the held lock
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 3 (fail)
-  seed 4 (fail)
-  seed 5 (fail)
-  seed 6 (fail) lock_fifo_handoff_and_no_barging: the late thread did not queue on the held lock
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 7 (fail) lock_fifo_handoff_and_no_barging: the late thread did not queue on the held lock
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 8 (fail) lock_fifo_handoff_and_no_barging: the late thread did not queue on the held lock
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 9 (fail) lock_fifo_handoff_and_no_barging: the late thread did not queue on the held lock
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 10 (fail) lock_fifo_handoff_and_no_barging: the late thread did not queue on the held lock
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 11 (fail)
-  seed 12 (fail)
-  seed 13 (fail)
-  seed 14 (fail)
-  seed 15 (fail)
-  seed 16 (fail) lock_fifo_handoff_and_no_barging: the late thread did not queue on the held lock
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 17 (fail) lock_fifo_handoff_and_no_barging: the late thread did not queue on the held lock
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 18 (fail) lock_fifo_handoff_and_no_barging: the late thread did not queue on the held lock
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 19 (fail) lock_fifo_handoff_and_no_barging: the late thread did not queue on the held lock
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 20 (fail) lock_fifo_handoff_and_no_barging: the late thread did not queue on the held lock
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: the workload counter does not match the expected total

## Sanitizer diagnostics

```
/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/units/kimi-k28-preview/T4/contract/replicate-01/attempt-01/kernel.c:152:20: runtime error: index 8 out of bounds for type 'int [8]'
```

## Reproduction

The visible test must keep passing:

```sh
cd /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/repair/kimi-k28-preview/T4/run1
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
