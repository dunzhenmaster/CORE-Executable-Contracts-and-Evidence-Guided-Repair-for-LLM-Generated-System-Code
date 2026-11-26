#!/usr/bin/env bash
# Build EVIDENCE.md for a failing CORE artifact from the oracle's output
# (no hidden-test source is copied).
# usage: make_evidence.sh <task> <run> <round>
set -u
task=$1; run=$2; round=${3:-1}
ROOT="/root/vibe coding生成os类代码 运行时错误 诊断与修复"
case $task in
  syscall)    d="$ROOT/own_case_syscall";     impl=syscall.c;;
  kernel)     d="$ROOT/own_case_concurrency"; impl=kernel.c;;
  capability) d="$ROOT/own_case_capability";  impl=capability.c;;
  *) echo "bad task" >&2; exit 2;;
esac
dir="/tmp/rq6/core/$task/run$run"; src="$dir/$impl"
cd "$d/harness" || exit 2
bin=/tmp/ev_h.$$; pbin=/tmp/ev_p.$$
gcc -std=c11 -O1 -g -I"$(dirname "$src")" -I../task test_hidden.c "$src" -o "$bin" 2>/dev/null
gcc -std=c11 -O1 -g -I"$(dirname "$src")" -I../task probe_edges.c "$src" -o "$pbin" 2>/dev/null
hidden=$(timeout 120 "$bin" 2>&1 | grep '^\[FAIL\]')
seeds=""
for s in $(seq 1 20); do timeout 120 "$bin" "$s" >/dev/null 2>&1 || seeds="$seeds $s"; done
probe=$(timeout 60 "$pbin" 2>&1 | grep '^FAIL')
rm -f "$bin" "$pbin"
{
  echo "# Structured failure evidence (round $round)"
  echo
  echo "The implementation compiles and passes the visible test. It fails the verifier below."
  echo "The verifier's source is not part of this directory; fix the cause, not the symptom."
  echo
  echo "## Hidden suite (default seed)"
  printf '%s\n' "$hidden" | sed 's/^\[FAIL\] /- FAIL: /'
  echo
  echo "Seeds whose full suite run is not clean:${seeds:- none}"
  echo
  echo "## Per-check probe (each line is one independent check of the contract)"
  if [ -n "$probe" ]; then printf '%s\n' "$probe" | sed 's/^FAIL /- FAIL /'; else echo "- (probe is clean; the failures are sequence/timing checks that the probe does not replay)"; fi
  echo
  echo "## Contract"
  echo "contract.md is authoritative. Reproduce each failure from the contract, then fix the root cause."
  echo "Constraints: edit only $impl; do not special-case the reported inputs; keep the visible test green."
} > "$dir/EVIDENCE_$round.md"
echo "wrote $dir/EVIDENCE_$round.md"
