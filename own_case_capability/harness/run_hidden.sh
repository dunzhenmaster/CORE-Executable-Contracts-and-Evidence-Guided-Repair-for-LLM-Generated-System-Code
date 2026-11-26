#!/usr/bin/env bash
# 编译并运行 capability-based object manager 的隐藏套件。
# 用法: ./run_hidden.sh <capability.c 路径> [rng-seed ...]
# 自带 timeout：实现挂死时退出码 124（hang 是一种运行时表现，须记录而不是忽略）。
if [ $# -lt 1 ]; then
    echo "usage: $0 <path-to-capability.c> [rng-seed ...]" >&2
    exit 2
fi
src=$1
shift
case "$src" in /*) ;; *) src="$(pwd)/$src" ;; esac
cd "$(dirname "$0")" || exit 1
bin=$(mktemp /tmp/test_cap.XXXXXX)
trap 'rm -f "$bin"' EXIT
gcc -std=c11 -Wall -Wextra -O1 -g -I"$(dirname "$src")" -I../task test_hidden.c "$src" -o "$bin" || exit 1
if [ $# -eq 0 ]; then
    timeout 120 "$bin"
else
    for s in "$@"; do
        echo "--- rng seed $s ---"
        timeout 120 "$bin" "$s"
    done
fi
