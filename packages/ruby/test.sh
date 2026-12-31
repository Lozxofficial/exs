#!/bin/sh
# Runs the Ruby tests on the host: builds ruby with the host C compiler and
# compares each test program's output (stdout and stderr) with its .out file.
# The tests are in files/share/ruby/tests, so exs has them too (the boot test
# runs them there).
#   packages/ruby/test.sh            run all
#   packages/ruby/test.sh --stress   also run under ASan with the GC
#                                    collecting every 3 allocations
set -e
pkg=$(cd "$(dirname "$0")" && pwd)
here=$pkg/files/share/ruby/tests
out=${TMPDIR:-/tmp}/exs-ruby-test
mkdir -p "$out"
cc=${CC:-cc}
$cc -std=gnu11 -O2 -w -o "$out/ruby" "$pkg/src/ruby.c" -lm
bins="$out/ruby"
if [ "$1" = "--stress" ]; then
    $cc -std=gnu11 -O1 -g -w -fsanitize=address -o "$out/ruby-asan" "$pkg/src/ruby.c" -lm
    bins="$bins $out/ruby-asan"
fi
export EXS_RUBY_LIB="$pkg/files/lib/ruby"
export ASAN_OPTIONS=detect_leaks=0:detect_stack_use_after_return=0
fail=0
n=0
for bin in $bins; do
    for t in "$here"/*.rb; do
        name=$(basename "$t" .rb)
        n=$((n + 1))
        if [ "$bin" = "$out/ruby-asan" ]; then stress=3; else stress=; fi
        input=/dev/null
        [ -f "$here/$name.in" ] && input="$here/$name.in"
        (cd "$here" && EXS_RUBY_GC_STRESS=$stress "$bin" "$name.rb" < "$input" > "$out/$name.txt" 2>&1) || true
        if cmp -s "$out/$name.txt" "$here/$name.out"; then
            echo "ok   $name ($(basename "$bin"))"
        else
            echo "FAIL $name ($(basename "$bin"))"
            diff "$here/$name.out" "$out/$name.txt" | head -20
            fail=$((fail + 1))
        fi
    done
done
echo "$((n - fail))/$n passed"
[ $fail -eq 0 ]
