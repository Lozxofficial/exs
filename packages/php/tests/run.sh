#!/bin/sh
# Compares exs php (host build) with real PHP 8.3 on every test here.
#   sh packages/php/tests/run.sh            (needs gcc and php on the host)
cd "$(dirname "$0")" || exit 1
gcc -O1 -g -w ../src/php.c -lm -lpthread -o /tmp/exs-php || exit 1
REAL="php -d display_errors=stdout -d log_errors=0 -d error_reporting=E_ALL -d zend.exception_ignore_args=0 -d zend.exception_string_param_max_len=15"
pass=0 fail=0
for t in *.php ../files/share/php/examples/*.php; do
    $REAL "$t" < /dev/null > /tmp/exs-php.exp 2>&1
    /tmp/exs-php "$t" < /dev/null > /tmp/exs-php.got 2>&1
    if cmp -s /tmp/exs-php.exp /tmp/exs-php.got; then pass=$((pass + 1)); else
        fail=$((fail + 1)); echo "FAIL $t"; diff /tmp/exs-php.exp /tmp/exs-php.got | head -20; fi
done
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
