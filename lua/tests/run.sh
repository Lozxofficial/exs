#!/bin/sh
# Runs each tests/*.lua with the given lua and compares its output with the .out next to it
# (what Lua 5.4 prints). Each program is also compiled with luac (when there is one beside
# lua) and its bytecode run, which must print the same.
#   sh lua/tests/run.sh build/host/lua
lua=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
luac=$(dirname "$lua")/luac
cd "$(dirname "$0")" || exit 1
tmp=${TMPDIR:-/tmp}/lua-test.$$
pass=0
fail=0
for t in *.lua; do
    name=${t%.lua}
    if "$lua" "$t" > "$tmp.out" 2>&1 && cmp -s "$tmp.out" "$name.out"; then
        pass=$((pass + 1))
    elif cmp -s "$tmp.out" "$name.out"; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        echo "FAIL $t"
        diff "$name.out" "$tmp.out" | head -10
    fi
    if [ -x "$luac" ]; then
        "$luac" -o "$tmp.luac" "$t" && "$lua" "$tmp.luac" > "$tmp.out" 2>&1
        # the chunk keeps its source name, so messages are the same
        if cmp -s "$tmp.out" "$name.out"; then pass=$((pass + 1)); else
            fail=$((fail + 1))
            echo "FAIL $t (compiled with luac)"
            diff "$name.out" "$tmp.out" | head -10
        fi
    fi
done
rm -f "$tmp.out" "$tmp.luac"
echo "lua tests: $pass passed, $fail failed"
[ "$fail" = 0 ]
