# EVIDENCE — T4 / contract / replicate-03

- Artifact: `kernel.c` (A1 frozen, sha256 `ee6e8af898a7f978a78a435c547caaeb5004860dfa39403ed6d1db63423010ff`).
- Visible test: PASS (`VISIBLE TESTS PASSED`).
- Hidden default: FAIL; failure lines: condvar_wait_signal: the signalled waiter did not return from k_cond_wait; condvar_broadcast_and_order: broadcast did not wake both waiters; deadlock_and_join: join error semantics were violated.
- Hidden seed scan: 0/20 clean.
- Probe: FAIL; failed checks: cond_signal_wakes_only_one; cond_broadcast_wakes_the_rest; cond_wakeup_order_is_fifo; join_self_and_unknown_denied.
- ASan/UBSan: hidden_fail (hidden assertion failed; no sanitizer diagnostic).

## Observed vs expected

Observed = the failure lines and check names below. Expected = the guarantee
with the same name in `contract.md` (the authority) and the header; every
listed check corresponds to one contract obligation. The hidden suite is not
in this directory and must not be searched for.

## Hidden assertion failures

```
[FAIL] condvar_wait_signal: the signalled waiter did not return from k_cond_wait
[FAIL] condvar_broadcast_and_order: broadcast did not wake both waiters
[FAIL] deadlock_and_join: join error semantics were violated
```

## Probe check failures

- `cond_signal_wakes_only_one`
- ` cond_broadcast_wakes_the_rest`
- ` cond_wakeup_order_is_fifo`
- ` join_self_and_unknown_denied`

## Seed scan failures

- seed 1 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 2 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 3 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 4 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 5 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 6 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 7 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 8 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 9 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 10 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 11 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 12 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 13 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 14 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 15 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 16 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 17 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 18 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 19 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  seed 20 (fail) condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated

## Reproduction

The visible test must keep passing:

```sh
cd /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261116_contract_effect_qwen4_r01/repair/qwen4-max/T4/run3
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
