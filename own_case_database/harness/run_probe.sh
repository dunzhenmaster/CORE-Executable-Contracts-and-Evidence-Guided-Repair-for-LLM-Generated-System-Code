#!/usr/bin/env bash
if [ $# -lt 1 ]; then echo "usage: $0 <db.c>" >&2; exit 2; fi
src=$1; case "$src" in /*) ;; *) src="$(pwd)/$src" ;; esac
cd "$(dirname "$0")" || exit 1
bin=$(mktemp /tmp/probe_db.XXXXXX); trap 'rm -f "$bin"' EXIT
gcc -std=c11 -Wall -Wextra -O1 -g -I"$(dirname "$src")" -I../task probe_edges.c "$src" -o "$bin" || exit 1
timeout 60 "$bin"
