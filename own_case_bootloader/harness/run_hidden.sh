#!/usr/bin/env bash
# usage: ./run_hidden.sh <boot.c> [rng-seed ...]
if [ $# -lt 1 ]; then echo "usage: $0 <boot.c> [seed ...]" >&2; exit 2; fi
src=$1; shift
case "$src" in /*) ;; *) src="$(pwd)/$src" ;; esac
cd "$(dirname "$0")" || exit 1
bin=$(mktemp /tmp/test_boot.XXXXXX); trap 'rm -f "$bin"' EXIT
gcc -std=c11 -Wall -Wextra -O1 -g -I"$(dirname "$src")" -I../task test_hidden.c "$src" -o "$bin" || exit 1
if [ $# -eq 0 ]; then timeout 60 "$bin"; else for s in "$@"; do echo "--- seed $s ---"; timeout 60 "$bin" "$s"; done; fi
