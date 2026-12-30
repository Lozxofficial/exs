#!/bin/sh
# Runs every tests/*.js with the js binary and compares its output with the
# .out file next to it (made with Node: TZ=UTC node t.js > t.out 2>/dev/null;
# the exit code goes on the last line as "exit N").
# usage: tests/run.sh [path/to/js]
JS=${1:-js}
cd "$(dirname "$0")" || exit 1
pass=0; fail=0
for t in *.js; do
    exp=${t%.js}.out
    [ -f "$exp" ] || continue
    out=$("$JS" "$t" 2>/dev/null < /dev/null; echo "exit $?")
    if [ "$out" = "$(cat "$exp")" ]; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        echo "FAIL $t"
    fi
done
echo "js tests: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
