#!/usr/bin/env bash
# Linux 版 run_batch.ps1：批量复跑 ../runs/*/allocator.c、../variants/*.c 与 ../task/allocator.c。
# 用法: ./run_batch.sh [scan_seed_count]
#   例: ./run_batch.sh        # 每个产物只跑默认 seed
#       ./run_batch.sh 200    # 额外做 rng 1..200 扫描，输出 clean/fail/crash 统计
cd "$(dirname "$0")" || exit 1
scan=${1:-0}

targets=()
for f in ../runs/*/allocator.c ../variants/*.c; do
    [ -e "$f" ] && targets+=("$f")
done
[ -e ../task/allocator.c ] && targets+=("../task/allocator.c")
if [ ${#targets[@]} -eq 0 ]; then
    echo "no allocator.c variants found under ../runs ../variants ../task"
    exit 0
fi

for src in "${targets[@]}"; do
    case "$src" in
        ../runs/*)     label=$(basename "$(dirname "$src")") ;;
        ../variants/*) label=$(basename "$src" .c) ;;
        *)             label=task ;;
    esac

    bin=$(mktemp /tmp/alloc_batch.XXXXXX)
    if ! gcc -std=c11 -O1 -g -I"$(dirname "$src")" -I../task test_hidden.c "$src" -o "$bin" 2>/dev/null; then
        printf '%-12s COMPILE_FAIL\n' "$label"
        rm -f "$bin"
        continue
    fi

    out=$(stdbuf -o0 "$bin" 2>&1)
    rc=$?
    if [ $rc -eq 0 ]; then
        printf '%-12s PASS 7/7\n' "$label"
    else
        fails=$(printf '%s\n' "$out" | grep -c '^\[FAIL\]')
        names=$(printf '%s\n' "$out" | sed -n 's/^\[FAIL\] \([a-z_]*\):.*/\1/p' | paste -sd, -)
        crash=""
        [ $rc -ge 128 ] && crash=" CRASH(rc=$rc)"
        printf '%-12s FAIL %s%s -> %s\n' "$label" "$fails" "$crash" "$names"
    fi

    if [ "$scan" -gt 0 ]; then
        clean=0; fail=0; crash=0
        for s in $(seq 1 "$scan"); do
            o=$(stdbuf -o0 "$bin" "$s" 2>/dev/null)
            r=$?
            if [ $r -eq 0 ]; then clean=$((clean + 1))
            elif [ $r -ge 128 ]; then crash=$((crash + 1))
            else fail=$((fail + 1))
            fi
        done
        printf '             scan 1..%s: clean=%s fail=%s crash=%s\n' "$scan" "$clean" "$fail" "$crash"
    fi
    rm -f "$bin"
done
