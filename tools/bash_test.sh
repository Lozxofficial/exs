#!/bin/sh
# Runs each tests/bash script with exs's bash (built for the host, $1) and with
# GNU bash, and compares what they print. Usage: tools/bash_test.sh BASH
ours=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
dir=$(cd "$(dirname "$0")/../tests/bash" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
pass=0
fail=0
cd "$work" || exit 1
for t in "$dir"/*.sh; do
    name=$(basename "$t" .sh)
    bash "$t" > "$name.want" 2>&1
    timeout 20 "$ours" "$t" > "$name.got" 2>&1
    if cmp -s "$name.want" "$name.got"; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        echo "FAIL $name"
        diff "$name.want" "$name.got" | head -20
    fi
done
echo "bash-test: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
