#!/bin/sh
# Tests for csc: each tests/cs/*.cs is compiled with the host build of csc and
# run on the host build of exs's JVM; the output must match tests/cs/<name>.out
# (written to look like what .NET prints). When a JDK is installed, the jars
# are also run on it with full verification, which catches bad bytecode.
CSC="${CSC:-build/host-csc/root/bin/csc}"
JVM="${JVM:-build/host/java}"
RT="${RT:-build/host-csc/root/lib/java/rt.jar}"
out="${OUT:-build/cs-test}"
mkdir -p "$out"
unset JAVA_TOOL_OPTIONS _JAVA_OPTIONS
fail=0
for f in tests/cs/*.cs; do
    n=$(basename "$f" .cs)
    exp="tests/cs/$n.out"
    if ! "$CSC" -o "$out/$n.jar" "$f" 2>"$out/$n.err"; then
        echo "FAIL (compile) $n"; head -5 "$out/$n.err"; fail=1; continue
    fi
    in=/dev/null
    [ -f "tests/cs/$n.in" ] && in="tests/cs/$n.in"
    "$JVM" -Xbootclasspath:"$RT" -jar "$out/$n.jar" <"$in" >"$out/$n.out" 2>&1
    if [ -n "$UPDATE" ]; then cp "$out/$n.out" "$exp"; echo "updated $n"; continue; fi
    if ! cmp -s "$exp" "$out/$n.out"; then
        echo "FAIL $n"; diff "$exp" "$out/$n.out" | head -20; fail=1; continue
    fi
    if command -v java >/dev/null 2>&1; then
        java -Xverify:all -jar "$out/$n.jar" <"$in" >"$out/$n.hotspot" 2>&1
        if ! cmp -s "$exp" "$out/$n.hotspot"; then
            echo "FAIL (HotSpot) $n"; diff "$exp" "$out/$n.hotspot" | head -10; fail=1; continue
        fi
    fi
    echo "pass $n"
done
exit $fail
