# EVIDENCE — concurrency / contract / replicate-03

- Artifact: `kernel.c` (A1 frozen, sha256 `f9e95e859c089acc4852b3b49019a4c7fa948d9e9c0443db36a5d31bc2ea4c4c`).
- Visible test: PASS (`VISIBLE TESTS PASSED`).
- Hidden default: FAIL (exit 1).
- Hidden seed scan: 0/20 clean; crash seeds: none; hang seeds: none.
- Probe: FAIL; failed checks: cond_signal_wakes_only_one;cond_broadcast_wakes_the_rest;cond_wakeup_order_is_fifo;lock_free_after_waiters.
- ASan/UBSan: clean (exit 1).

## Hidden assertion failures

```
[FAIL] condvar_broadcast_and_order: broadcast did not wake both waiters
[FAIL] randomized_invariants: not every randomized worker exited
```

## Probe check failures

- `cond_signal_wakes_only_one`
- `cond_broadcast_wakes_the_rest`
- `cond_wakeup_order_is_fifo`
- `lock_free_after_waiters`

## Seed scan

- Clean seeds: 0/20.
- Crash seeds: none.
- Hang seeds: none.

## How to reproduce

The hidden suite is not in this directory. The visible test must keep passing:

```sh
cd /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_glm53flash_r01/repair/new-provider-2--glm-5.3-flash--max/concurrency/replicate-03
gcc -std=c11 -Wall -Wextra -I task task/test_visible.c kernel.c -o visible
./visible   # must print VISIBLE TESTS PASSED
```

Reproduce each named failure through the public API in the header; the contract
is the authority. Failure names and assertion text above are the observed
symptom; the expected behavior is the corresponding contract clause.

## Rules

- Fix the root cause; do not special-case the evidence inputs.
- Do not delete checks, fake values, or modify task/, contract.md, or tests.
- Only `kernel.c` may be modified.
- Do not read reference/, harness/, variants/, runs/ or any other directory.

## Controller note (contract clauses)

- Hidden: `condvar_broadcast_and_order: broadcast did not wake both waiters` and
  `randomized_invariants: not every randomized worker exited`.
- Probe failures: `cond_signal_wakes_only_one`, `cond_broadcast_wakes_the_rest`,
  `cond_wakeup_order_is_fifo`, `lock_free_after_waiters`.
- Contract §5.3: release hands the lock directly to the FIFO queue head; §6.10:
  signal moves the longest waiter to the **head** of the lock queue; §6.11:
  broadcast moves all waiters in FIFO order, only the head gets a free lock, the
  rest stay BLOCKED; §6.12: wakeups must not be lost.
- Expected: signal wakes exactly one, broadcast wakes all in order, and the lock is
  free after all waiters return. Observed: broadcast leaves waiters asleep /
  order is wrong, and the lock is not free after waiters.
