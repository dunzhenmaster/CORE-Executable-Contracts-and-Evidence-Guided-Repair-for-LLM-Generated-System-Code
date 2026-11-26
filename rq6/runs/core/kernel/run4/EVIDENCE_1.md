# Structured failure evidence (round 1)

The implementation compiles and passes the visible test. It fails the verifier below.
The verifier's source is not part of this directory; fix the cause, not the symptom.

## Hidden suite (default seed)
- FAIL: condvar_wait_signal: the signalled waiter was not kept waiting for the lock to be released

Seeds whose full suite run is not clean: 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20

## Per-check probe (each line is one independent check of the contract)
- (probe is clean; the failures are sequence/timing checks that the probe does not replay)

## Contract
contract.md is authoritative. Reproduce each failure from the contract, then fix the root cause.
Constraints: edit only kernel.c; do not special-case the reported inputs; keep the visible test green.
