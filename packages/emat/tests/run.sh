#!/bin/sh
# Host test for emat: builds it with the host C compiler and runs every
# tests/*.m that has a .out file next to it, comparing the output.
#   packages/emat/tests/run.sh          (from anywhere)
#   EMAT=/path/to/emat run.sh           (test a binary built for exs, which runs on Linux too)
set -e
here=$(cd "$(dirname "$0")" && pwd)
bin=${EMAT:-}
if [ -z "$bin" ]; then
    bin=$(mktemp)
    ${CC:-cc} -std=gnu11 -O1 -o "$bin" "$here/../src/emat.c" -lm
fi
fail=0
for out in "$here"/*.out; do
    t=${out%.out}
    got=$(cd "$here" && "$bin" "$(basename "$t").m" 2>&1) || true
    if [ "$got" = "$(cat "$out")" ]; then
        echo "PASS  $(basename "$t")"
    else
        echo "FAIL  $(basename "$t")"
        printf '%s\n' "$got" | diff "$out" - | head -20
        fail=1
    fi
done
[ -z "${EMAT:-}" ] && rm -f "$bin"
exit $fail
