# EVIDENCE — T6 / contract / replicate-02

- Artifact: `capability.c` (A1 frozen, sha256 `68f9c46907fdd0636cb5cb98d9da36f42ea54a7c3a985917ef88e55cd586ccaa`).
- Visible test: PASS (`VISIBLE TESTS PASSED`).
- Hidden default: HANG; failure lines: none.
- Hidden seed scan: 0/20 clean.
- Probe: CRASH; failed checks: none.
- ASan/UBSan: hang (timeout).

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

- skipped: default hidden hangs

## Reproduction

The visible test must keep passing:

```sh
cd /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01/repair/minimax-m3.1-flash/T6/run2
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
