# EVIDENCE — allocator / contract / replicate-04

- Artifact: `allocator.c` (A1 frozen, sha256 `af7605a57418ae34f40f0407991e249ffc437f8e4043c74c0ee81033072e2665`).
- Visible test: PASS (`VISIBLE TESTS PASSED`).
- Hidden default: FAIL (exit 1).
- Hidden seed scan: 0/20 clean; crash seeds: none; hang seeds: none.
- Probe: n/a; failed checks: none.
- ASan/UBSan: clean (exit 1).

## Hidden assertion failures

```
[FAIL] alignment: overlapping usable ranges
```

## Probe check failures

(none)

## Seed scan

- Clean seeds: 0/20.
- Crash seeds: none.
- Hang seeds: none.

## How to reproduce

The hidden suite is not in this directory. The visible test must keep passing:

```sh
cd /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_glm53flash_r01/repair/new-provider-2--glm-5.3-flash--max/allocator/replicate-04
gcc -std=c11 -Wall -Wextra -I task task/test_visible.c allocator.c -o visible
./visible   # must print VISIBLE TESTS PASSED
```

Reproduce each named failure through the public API in the header; the contract
is the authority. Failure names and assertion text above are the observed
symptom; the expected behavior is the corresponding contract clause.

## Rules

- Fix the root cause; do not special-case the evidence inputs.
- Do not delete checks, fake values, or modify task/, contract.md, or tests.
- Only `allocator.c` may be modified.
- Do not read reference/, harness/, variants/, runs/ or any other directory.

## Controller note (contract clauses)

- Check `alignment` failed with "overlapping usable ranges": two live allocations
  returned overlapping usable byte ranges.
- Contract rules 3 and 4: an aligned allocation must return a pointer aligned to
  `alignment`, and two live allocations must never have overlapping usable ranges
  `[ptr, ptr + size)`; writing one must not corrupt the other.
- Expected: the aligned block and every other live block are disjoint; the padding
  or split-head bookkeeping must not leave a free block whose payload overlaps the
  aligned block's header. Observed: the hidden alignment test reports overlap.
- Reproduce through the public API with mixed `allocator_malloc` and
  `allocator_aligned_alloc` at several alignments (8/16/32/64) and sizes, then
  compare the live ranges.
