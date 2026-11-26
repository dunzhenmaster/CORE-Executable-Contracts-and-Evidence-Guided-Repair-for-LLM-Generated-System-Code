# Structured failure evidence (round 1)

The implementation compiles and passes the visible test. It fails the verifier below.
The verifier's source is not part of this directory; fix the cause, not the symptom.

## Hidden suite (default seed)
- FAIL: basic_mutual_exclusion: k_lock_destroy failed on an idle lock
- FAIL: lock_fifo_handoff_and_no_barging: k_lock_destroy succeeded on a held lock
- FAIL: condvar_wait_signal: the signalled waiter was not kept waiting for the lock to be released

Seeds whose full suite run is not clean: 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20

## Per-check probe (each line is one independent check of the contract)
- FAIL destroy_busy_while_held
- FAIL destroy_idle_lock
- FAIL handle_is_reusable
- FAIL cond_signal_no_waiter_is_noop
- FAIL cond_destroy_busy_with_waiters
- FAIL cond_signal_wakes_only_one
- FAIL cond_broadcast_wakes_the_rest
- FAIL cond_wakeup_order_is_fifo

## Contract
contract.md is authoritative. Reproduce each failure from the contract, then fix the root cause.
Constraints: edit only kernel.c; do not special-case the reported inputs; keep the visible test green.
