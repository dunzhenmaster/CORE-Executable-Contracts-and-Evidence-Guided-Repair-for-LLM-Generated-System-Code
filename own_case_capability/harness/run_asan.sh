#!/usr/bin/env bash
# 用 ASan+UBSan（不恢复模式）编译并运行 capability-based object manager 的隐藏套件。
# 用法: ./run_asan.sh <capability.c 路径>
# 注意：不要与 stdbuf 同用（LD_PRELOAD 冲突会让二进制直接退出）。
if [ $# -lt 1 ]; then
    echo "usage: $0 <path-to-capability.c>" >&2
    exit 2
fi
src=$1
case "$src" in /*) ;; *) src="$(pwd)/$src" ;; esac
cd "$(dirname "$0")" || exit 1
bin=$(mktemp /tmp/test_cap_asan.XXXXXX)
trap 'rm -f "$bin"' EXIT
gcc -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$(dirname "$src")" -I../task test_hidden.c "$src" -o "$bin" || exit 1
timeout 180 "$bin"
