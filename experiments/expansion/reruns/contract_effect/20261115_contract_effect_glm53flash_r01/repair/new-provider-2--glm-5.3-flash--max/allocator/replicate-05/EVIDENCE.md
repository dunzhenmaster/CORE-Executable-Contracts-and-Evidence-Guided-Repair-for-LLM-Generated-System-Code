# EVIDENCE — allocator / contract / replicate-05

- Artifact: `allocator.c` (A1 frozen, sha256 `a07c815546ef4cf1015c2e782221d4451ee22eef1b541d8a3eeb9fb5f319ab4c`).
- Visible test: PASS (`VISIBLE TESTS PASSED`).
- Hidden default: FAIL (exit -11).
- Hidden seed scan: 0/20 clean; crash seeds: 1,2,3,4,5,6,7,9,10,11,12,13,14,15,16,17,18,19,20; hang seeds: 8.
- Probe: n/a; failed checks: none.
- ASan/UBSan: sanitizer (exit 1).

## Hidden assertion failures

(no `[FAIL]` line captured; see seed scan below)

## Probe check failures

(none)

## Seed scan

- Clean seeds: 0/20.
- Crash seeds: 1,2,3,4,5,6,7,9,10,11,12,13,14,15,16,17,18,19,20.
- Hang seeds: 8.

## Sanitizer

```
allocator.c:66:30: runtime error: member access within misaligned address 0x2323232323232323 for type 'struct span', which requires 8 byte alignment
```

## How to reproduce

The hidden suite is not in this directory. The visible test must keep passing:

```sh
cd /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_glm53flash_r01/repair/new-provider-2--glm-5.3-flash--max/allocator/replicate-05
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

- Hidden default exits with SIGSEGV (-11); seed 8 hangs; seeds 1–7/9–20 crash.
- UBSan: `allocator.c:66:30: member access within misaligned address
  0x2323232323232323 for type 'struct span'`. The poison byte 0x23 (''#'') indicates
  the span pointer was read from memory filled with the test pattern, i.e. a
  corrupted or misaligned free-list/span pointer, not merely a bad user pointer.
- Contract rules 2–4 and 8: 8-byte-aligned results, no overlap, reusable freed
  memory with coalescing. The crash is a structural bookkeeping bug on some
  allocation/free sequence, not a visible-test failure (visible passes).
- Reproduce with mixed allocation/free/realloc sequences that exercise span
  splitting (`span_take`) at non-trivial sizes; UBSan aborts at the span write.
