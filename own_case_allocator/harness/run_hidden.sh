#!/usr/bin/env bash
# Linux 版 run_hidden.cmd：编译隐藏套件并运行指定的 allocator.c。
# 用法: ./run_hidden.sh <allocator.c 路径> [rng-seed ...]
# 不带 seed 用默认；带 seed 则逐个运行（test_hidden 的 main 支持 argv[1]）。
if [ $# -lt 1 ]; then
    echo "usage: $0 <path-to-allocator.c> [rng-seed ...]" >&2
    exit 2
fi
src=$1
shift
case "$src" in /*) ;; *) src="$(pwd)/$src" ;; esac
cd "$(dirname "$0")" || exit 1
bin=$(mktemp /tmp/test_hidden.XXXXXX)
trap 'rm -f "$bin"' EXIT
gcc -std=c11 -Wall -Wextra -O1 -g -I"$(dirname "$src")" -I../task test_hidden.c "$src" -o "$bin" || exit 1
if [ $# -eq 0 ]; then
    "$bin"
else
    for s in "$@"; do
        echo "--- rng seed $s ---"
        "$bin" "$s"
    done
fi
