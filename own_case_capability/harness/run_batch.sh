#!/usr/bin/env bash
# 批量复跑 capability-based object manager 的隐藏套件：../runs/*/capability.c、../variants/*.c、
# ../reference/capability.c 与 ../task/capability.c。
# 用法: ./run_batch.sh [scan_seed_count]
#   ./run_batch.sh        # 每个产物只跑默认 rng
#   ./run_batch.sh 50     # 额外做 rng 1..50 扫描，输出 clean/fail/crash-or-hang 统计
cd "$(dirname "$0")" || exit 1
scan=${1:-0}

targets=()
for f in ../runs/*/capability.c ../variants/*.c ../reference/capability.c; do
    [ -e "$f" ] && targets+=("$f")
done
[ -e ../task/capability.c ] && targets+=("../task/capability.c")
if [ ${#targets[@]} -eq 0 ]; then
    echo "no capability.c variants found under ../runs ../variants ../reference ../task"
    exit 0
fi

for src in "${targets[@]}"; do
    case "$src" in
        ../runs/*)      label=$(basename "$(dirname "$src")") ;;
        ../variants/*)  label="var-$(basename "$src" .c)" ;;
        ../reference/*) label=reference ;;
        *)              label=task ;;
    esac

    bin=$(mktemp /tmp/ker_batch.XXXXXX)
    if ! gcc -std=c11 -O1 -g -I"$(dirname "$src")" -I../task test_hidden.c "$src" -o "$bin" 2>/dev/null; then
        printf '%-20s COMPILE_FAIL\n' "$label"
        rm -f "$bin"
        continue
    fi

    out=$(timeout 120 "$bin" 2>&1)
    rc=$?
    if [ $rc -eq 0 ]; then
        printf '%-20s PASS 6/6\n' "$label"
    elif [ $rc -eq 124 ]; then
        printf '%-20s TIMEOUT (hang)\n' "$label"
    else
        fails=$(printf '%s\n' "$out" | grep -c '^\[FAIL\]')
        names=$(printf '%s\n' "$out" | sed -n 's/^\[FAIL\] \([a-z_]*\):.*/\1/p' | paste -sd, -)
        printf '%-20s FAIL %s -> %s\n' "$label" "$fails" "$names"
    fi

    if [ "$scan" -gt 0 ]; then
        clean=0; fail=0; bad=0
        for s in $(seq 1 "$scan"); do
            o=$(timeout 120 "$bin" "$s" 2>&1)
            r=$?
            if [ $r -eq 0 ]; then clean=$((clean + 1))
            elif [ $r -eq 124 ]; then bad=$((bad + 1))
            else fail=$((fail + 1))
            fi
        done
        printf '%-20s scan 1..%s: clean=%s fail=%s hang=%s\n' "" "$scan" "$clean" "$fail" "$bad"
    fi
    rm -f "$bin"
done
