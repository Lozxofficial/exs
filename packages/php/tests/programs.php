<?php
// A few realistic programs.
declare(strict_types=1);
namespace App\Models;
use InvalidArgumentException as IAE;

// 1. a bank account with exceptions
final class Account {
    private array $log = [];
    public function __construct(private readonly string $owner, private float $balance = 0.0) {}
    public function deposit(float $amt): static { if ($amt <= 0) throw new IAE("Deposit must be positive"); $this->balance += $amt; $this->log[] = "+$amt"; return $this; }
    public function withdraw(float $amt): static { if ($amt > $this->balance) throw new \RuntimeException(sprintf("Insufficient funds: %.2f < %.2f", $this->balance, $amt)); $this->balance -= $amt; $this->log[] = "-$amt"; return $this; }
    public function balance(): float { return $this->balance; }
    public function history(): string { return implode(" ", $this->log); }
}
$acc = new Account("Ann", 100);
$acc->deposit(50)->withdraw(30.5);
try { $acc->withdraw(1000); } catch (\RuntimeException $e) { echo $e->getMessage(), "\n"; }
try { $acc->deposit(-1); } catch (IAE $e) { echo get_class($e), ": ", $e->getMessage(), "\n"; }
printf("Balance: %.2f (%s)\n", $acc->balance(), $acc->history());

// 2. word frequency
$text = "the quick brown fox jumps over the lazy dog the fox";
$freq = array_count_values(str_word_count(strtolower($text), 1));
arsort($freq);
foreach (array_slice($freq, 0, 3, true) as $w => $c) echo str_pad($w, 8), str_repeat("*", $c), "\n";

// 3. matrix multiply and pretty print
function matmul(array $a, array $b): array {
    $r = [];
    foreach ($a as $i => $row) foreach (array_keys($b[0]) as $j) $r[$i][$j] = array_sum(array_map(fn($k) => $row[$k] * $b[$k][$j], array_keys($row)));
    return $r;
}
foreach (matmul([[1, 2], [3, 4]], [[5, 6], [7, 8]]) as $row) echo implode("\t", $row), "\n";

// 4. primes with a generator
function primes(): \Generator { $n = 2; while (true) { $is = true; for ($d = 2; $d * $d <= $n; $d++) if ($n % $d == 0) { $is = false; break; } if ($is) yield $n; $n++; } }
$out = []; foreach (primes() as $p) { if ($p > 50) break; $out[] = $p; } echo implode(",", $out), "\n";

// 5. linked list + iterator
class LinkedList implements \IteratorAggregate, \Countable {
    private ?array $head = null; private int $n = 0;
    public function push(mixed $v): void { $this->head = ['v' => $v, 'next' => $this->head]; $this->n++; }
    public function getIterator(): \Generator { for ($c = $this->head; $c !== null; $c = $c['next']) yield $c['v']; }
    public function count(): int { return $this->n; }
}
$l = new LinkedList; foreach (['a', 'b', 'c'] as $v) $l->push($v);
echo count($l), ": ", implode("->", iterator_to_array($l, false)), "\n";

// 6. string processing: caesar, palindromes, roman numerals
$caesar = fn(string $s, int $k) => preg_replace_callback('/[a-z]/i', function ($m) use ($k) { $b = ctype_upper($m[0]) ? 65 : 97; return chr(($k + ord($m[0]) - $b) % 26 + $b); }, $s);
echo $caesar("Hello, World!", 3), "\n";
$isPal = fn($s) => ($c = preg_replace('/[^a-z0-9]/', '', strtolower($s))) === strrev($c);
var_dump($isPal("A man, a plan, a canal: Panama"), $isPal("hello"));
function roman(int $n): string { $m = ['M' => 1000, 'CM' => 900, 'D' => 500, 'CD' => 400, 'C' => 100, 'XC' => 90, 'L' => 50, 'XL' => 40, 'X' => 10, 'IX' => 9, 'V' => 5, 'IV' => 4, 'I' => 1]; $r = ''; foreach ($m as $s => $v) { $r .= str_repeat($s, intdiv($n, $v)); $n %= $v; } return $r; }
echo roman(1994), " ", roman(2024), "\n";

// 7. sorting records
$people = [['name' => 'Bob', 'age' => 25], ['name' => 'alice', 'age' => 30], ['name' => 'Carol', 'age' => 25]];
usort($people, fn($a, $b) => [$a['age'], strtolower($a['name'])] <=> [$b['age'], strtolower($b['name'])]);
echo implode(", ", array_map(fn($p) => "{$p['name']} ({$p['age']})", $people)), "\n";
$byAge = [];
foreach ($people as ['name' => $n, 'age' => $a]) $byAge[$a][] = $n;
ksort($byAge); echo json_encode($byAge), "\n";

// 8. static/self/closures binding
class Registry { private static array $items = []; public static function add(string $k, callable $f): void { static::$items[$k] = $f; } public static function call(string $k, ...$args) { return (self::$items[$k])(...$args); } }
Registry::add('sum', fn(...$n) => array_sum($n)); Registry::add('up', 'strtoupper');
echo Registry::call('sum', 1, 2, 3), " ", Registry::call('up', 'abc'), "\n";
class Temp { public function __construct(private float $c) {} }
$peek = fn() => $this->c; echo \Closure::bind($peek, new Temp(21.5), Temp::class)(), "\n";
echo __NAMESPACE__, " ", Account::class, " ", __LINE__, " ", basename(__FILE__), " ", __FUNCTION__, "|\n";

// 10. sprintf table
foreach ([['Apple', 1.5, 3], ['Banana', 0.25, 12]] as [$n, $p, $q]) printf("%-8s %6.2f x %3d = %8.2f\n", $n, $p, $q, $p * $q);
echo str_pad('', 20, '-'), "\n", date('Y') >= 2024 ? "year ok" : "bad", "\n";
