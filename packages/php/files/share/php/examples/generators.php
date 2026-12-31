<?php
// Generators, closures and exceptions.
function primes(): Generator {
    for ($n = 2; ; $n++) {
        for ($d = 2; $d * $d <= $n; $d++) if ($n % $d == 0) continue 2;
        yield $n;
    }
}
function take(iterable $it, int $n): array {
    $out = [];
    foreach ($it as $v) { if (count($out) >= $n) break; $out[] = $v; }
    return $out;
}
echo "primes: ", implode(" ", take(primes(), 10)), "\n";

$fib = function (int $n) use (&$fib) { return $n < 2 ? $n : $fib($n - 1) + $fib($n - 2); };
echo "fib(20) = ", $fib(20), "\n";

function checked(int $age): int {
    if ($age < 0) throw new InvalidArgumentException("age cannot be negative: $age");
    return $age;
}
foreach ([30, -1] as $age) {
    try { echo "age ", checked($age), " ok\n"; }
    catch (InvalidArgumentException $e) { echo get_class($e), ": ", $e->getMessage(), "\n"; }
    finally { echo "checked $age\n"; }
}
