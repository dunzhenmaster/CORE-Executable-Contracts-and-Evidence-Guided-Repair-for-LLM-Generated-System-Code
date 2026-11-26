#!/usr/bin/env bash
# RQ6 gate: independently verify one artifact.
# usage: gate.sh <arm> <task> <run> <round>
#   arm: baseline|core, task: syscall|kernel|capability, round: 0..2
# Writes <dir>/GATE_<round>.txt and appends one line to rq6/results.csv.
set -u
arm=$1; task=$2; run=$3; round=${4:-0}
ROOT="/root/vibe coding生成os类代码 运行时错误 诊断与修复"
case $task in
  syscall)    d="$ROOT/own_case_syscall";     impl=syscall.c;    hdr=syscall.h;;
  kernel)     d="$ROOT/own_case_concurrency"; impl=kernel.c;     hdr=kernel.h;;
  capability) d="$ROOT/own_case_capability";  impl=capability.c; hdr=capability.h;;
  *) echo "bad task" >&2; exit 2;;
esac
dir="/tmp/rq6/$arm/$task/run$run"
src="$dir/$impl"
note=""
[ -f "$src" ] || { echo "missing $src" >&2; exit 2; }

# the given task files must be unmodified
for f in "$dir/task/SPEC.md" "$dir/task/$hdr" "$dir/task/test_visible.c"; do
  cmp -s "$f" "$d/task/$(basename "$f")" || note="$note task_file_modified:$(basename "$f")"
done

vis=$(cd "$dir" && gcc -std=c11 -Wall -Wextra -O1 -I task task/test_visible.c "$impl" -o /tmp/gv.$$ 2>/dev/null && timeout 60 /tmp/gv.$$ 2>&1 | tail -1)
visible=FAIL; [ "$vis" = "VISIBLE TESTS PASSED" ] && visible=PASS
rm -f /tmp/gv.$$

cd "$d/harness" || exit 2
bin=/tmp/gh.$$; abin=/tmp/ga.$$; pbin=/tmp/gp.$$
gcc -std=c11 -O1 -g -I"$(dirname "$src")" -I../task test_hidden.c "$src" -o "$bin" 2>/dev/null || { echo "hidden COMPILE_FAIL"; exit 1; }
def=$(timeout 120 "$bin" 2>&1); drc=$?
hnames=$(printf '%s\n' "$def" | sed -n 's/^\[FAIL\] \([a-z_]*\):.*/\1/p' | paste -sd, -)
clean=0; bad=0
for s in $(seq 1 20); do timeout 120 "$bin" "$s" >/dev/null 2>&1 && clean=$((clean+1)) || bad=$((bad+1)); done
hidden=PASS; [ $drc -ne 0 ] && hidden=FAIL
gcc -std=c11 -O1 -g -I"$(dirname "$src")" -I../task probe_edges.c "$src" -o "$pbin" 2>/dev/null
probe_out=$(timeout 60 "$pbin" 2>&1); pnames=$(printf '%s\n' "$probe_out" | sed -n 's/^FAIL //p' | paste -sd, -); pfail=$(printf '%s\n' "$probe_out" | grep -c '^FAIL')
gcc -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -I"$(dirname "$src")" -I../task test_hidden.c "$src" -o "$abin" 2>/dev/null
asan_out=$(timeout 180 "$abin" 2>&1); arc=$?
asan=clean; [ $arc -ne 0 ] && asan=fail
rm -f "$bin" "$pbin" "$abin"

final=PASS
[ "$visible" = PASS ] && [ "$hidden" = PASS ] && [ "$pfail" -eq 0 ] && [ "$asan" = clean ] || final=FAIL

{
  echo "arm=$arm task=$task run=$run round=$round"
  echo "visible=$visible"
  echo "hidden_default=$hidden names=$hnames"
  echo "hidden_rng_clean=$clean/20"
  echo "probe_fail=$pfail names=$pnames"
  echo "asan=$asan"
  echo "final=$final"
  echo "note=$note"
} > "$dir/GATE_$round.txt"
command -v printf >/dev/null && printf '%s\n' "$arm,$task,$run,$round,$visible,$hidden,$clean,$hnames,$pfail,$pnames,$asan,$final,$note" >> "$ROOT/rq6/results_raw.csv"
echo "$arm $task run$run round$round: final=$final visible=$visible hidden=$hidden($clean/20) probe_fail=$pfail asan=$asan${note:+ note=$note}"
