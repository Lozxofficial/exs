#!/bin/sh
# Differential tests for cc: each tests/cc/*.c and *.cpp is built with the host
# gcc/g++ and with cc (CC, default build/host-cc/cc), and their output compared.
CC="${CC:-build/host-cc/cc}"
out="${OUT:-build/cc-test}"
mkdir -p "$out"
fail=0
for f in tests/cc/*.c tests/cc/*.cpp; do
    n=$(basename "$f")
    case "$f" in
    *.cpp) ref="g++ -std=c++17 -w"; lang="-x c++" ;;
    *) ref="gcc -w"; lang="" ;;
    esac
    $ref -o "$out/$n.ref" "$f" -lm || { echo "host compiler failed: $n"; fail=1; continue; }
    if ! $CC $lang -o "$out/$n.cc" "$f" 2>"$out/$n.err"; then
        echo "FAIL (compile) $n"; head -5 "$out/$n.err"; fail=1; continue
    fi
    "$out/$n.ref" >"$out/$n.exp" 2>&1
    "$out/$n.cc" >"$out/$n.out" 2>&1
    if cmp -s "$out/$n.exp" "$out/$n.out"; then echo "pass $n"; else echo "FAIL $n"; diff "$out/$n.exp" "$out/$n.out" | head -20; fail=1; fi
done
exit $fail
