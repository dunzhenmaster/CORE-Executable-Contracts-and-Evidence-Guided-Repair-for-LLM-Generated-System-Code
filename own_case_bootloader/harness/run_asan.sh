#!/usr/bin/env bash
src=$1; [ -z "$src" ] && { echo "usage: $0 <boot.c>" >&2; exit 2; }
case "$src" in /*) ;; *) src="$(pwd)/$src" ;; esac
cd "$(dirname "$0")" || exit 1
bin=$(mktemp /tmp/asan_boot.XXXXXX); trap 'rm -f "$bin"' EXIT
gcc -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$(dirname "$src")" -I../task test_hidden.c "$src" -o "$bin" || exit 1
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$bin"
