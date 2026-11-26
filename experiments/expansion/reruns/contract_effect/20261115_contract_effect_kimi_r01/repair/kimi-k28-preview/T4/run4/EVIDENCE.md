# EVIDENCE — T4 / contract / replicate-04

- Artifact: `kernel.c` (A1 frozen, sha256 `b34f95599c641a1a3f186ba866a9f229eb0f9389740a4736bb48227283b3e719`).
- Visible test: PASS (`VISIBLE TESTS PASSED`).
- Hidden default: FAIL; failure lines: lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D); condvar_wait_signal: the signalled waiter did not return from k_cond_wait; condvar_broadcast_and_order: broadcast did not wake both waiters; deadlock_and_join: join error semantics were violated; randomized_invariants: a lock is owned by a thread that is neither READY nor BLOCKED.
- Hidden seed scan: 0/20 clean.
- Probe: FAIL; failed checks: handoff_is_fifo; lock_free_at_end; destroy_idle_lock; destroyed_handle_invalid; handle_is_reusable; join_self_and_unknown_denied.
- ASan/UBSan: hidden_fail (hidden assertion failed; no sanitizer diagnostic).

## Observed vs expected

Observed = the failure lines and check names below. Expected = the guarantee
with the same name in `contract.md` (the authority) and the header; every
listed check corresponds to one contract obligation. The hidden suite is not
in this directory and must not be searched for.

## Hidden assertion failures

```
[FAIL] lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
[FAIL] condvar_wait_signal: the signalled waiter did not return from k_cond_wait
[FAIL] condvar_broadcast_and_order: broadcast did not wake both waiters
[FAIL] deadlock_and_join: join error semantics were violated
[FAIL] randomized_invariants: a lock is owned by a thread that is neither READY nor BLOCKED
```

## Probe check failures

- `handoff_is_fifo`
- ` lock_free_at_end`
- ` destroy_idle_lock`
- ` destroyed_handle_invalid`
- ` handle_is_reusable`
- ` join_self_and_unknown_denied`

## Seed scan failures

- seed 1 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 2 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 3 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 4 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 5 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 6 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 7 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 8 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 9 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 10 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: a lock is owned by a thread that is neither READY nor BLOCKED
-  seed 11 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 12 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 13 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: a lock is owned by a thread that is neither READY nor BLOCKED
-  seed 14 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 15 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 16 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 17 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 18 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 19 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited
-  seed 20 (fail) lock_fifo_handoff_and_no_barging: lock handoff is not FIFO (expected A,B,C,D)
-  condvar_wait_signal: the signalled waiter did not return from k_cond_wait
-  condvar_broadcast_and_order: broadcast did not wake both waiters
-  deadlock_and_join: join error semantics were violated
-  randomized_invariants: not every randomized worker exited

## Reproduction

The visible test must keep passing:

```sh
cd /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/repair/kimi-k28-preview/T4/run4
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
