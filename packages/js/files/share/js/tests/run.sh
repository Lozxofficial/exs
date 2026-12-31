#!/bin/sh
# Runs every *.js here with js and compares what it prints with the .out
# file next to it, which Node printed (TZ=UTC node t.js > t.out).
# usage: run.sh [path/to/js]   (on exs: sh /usr/share/js/tests/run.sh)
JS=${1:-js}
cd "$(dirname "$0")" || exit 1
pass=0; fail=0
for t in *.js; do
    exp=${t%.js}.out
    [ -f "$exp" ] || continue
    if "$JS" "$t" 2>/dev/null < /dev/null | cmp -s - "$exp"; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        echo "FAIL $t"
    fi
done
echo "js tests: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
