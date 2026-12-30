#!/bin/sh
# Runs the Perl tests: each tests/NAME.pl is run and its output (stdout and
# stderr) compared with tests/NAME.out, which came from the real perl.
#   tests/run.sh                  build perl with the host compiler, test it
#   PERL=build/pkgbin/perl/src/perl tests/run.sh   test the exs build (exs
#                                 programs run natively on Linux)
#   tests/run.sh --regen          remake the .out files with the host perl
set -e
here=$(cd "$(dirname "$0")" && pwd)
case "$PERL" in
"" | /*) ;;
*) PERL="$PWD/$PERL" ;;
esac
cd "$here"
if [ "$1" = "--regen" ]; then
    for t in *.pl; do perl "$t" > "${t%.pl}.out" 2>&1 || true; done
    exit 0
fi
if [ -z "$PERL" ]; then
    PERL=/tmp/perl-host-test
    ${CC:-cc} -O1 -g -w ../src/perl.c -lm -o "$PERL"
fi
pass=0
fail=0
for t in *.pl; do
    if timeout 60 "$PERL" "$t" > "/tmp/perl-test-$$.out" 2>&1 && cmp -s "/tmp/perl-test-$$.out" "${t%.pl}.out" ||
       cmp -s "/tmp/perl-test-$$.out" "${t%.pl}.out"; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        echo "FAIL $t"
        diff "${t%.pl}.out" "/tmp/perl-test-$$.out" | head -20
    fi
done
rm -f "/tmp/perl-test-$$.out"
echo "perl tests: $pass passed, $fail failed"
[ "$fail" = 0 ]
