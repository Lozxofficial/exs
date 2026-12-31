<?php
class D { function __construct(public $n) {} function __destruct() { echo "bye {$this->n}\n"; } }
$a = new D("a"); $b = new D("b");
function scope() { $t = new D("temp"); echo "in scope\n"; } scope();
$x = 10;
$f = function () use ($x) { return $x; }; $x = 20; echo $f(), "\n";
$arr = ['one' => 1, 'two' => 2];
extract($arr); echo $one + $two, "\n";
$name = 'dyn'; $$name = 'variable variable'; echo $dyn, "\n";
echo compact('one', 'two')['two'], "\n";
$i = 5; $j = $i++ + ++$i; echo "$i $j\n";
$s = "a"; $s++; echo $s, " "; $z = "Az"; $z++; echo $z, " "; $zz = "zz"; $zz++; echo $zz, "\n";
echo str_repeat("ab", 3) . PHP_EOL;
echo implode(",", range('a', 'e')), " ", implode(",", range(10, 0, 3)), " ", implode(",", range(0, 1, 0.25)), "\n";
var_dump((string)1.0, 7.0 / 2, 1e3, (int)"1e3", 0.1 + 0.7, floor(5), sqrt(16), 10 ** 20, PHP_INT_MAX, -PHP_INT_MAX - 1, 9007199254740993);
var_dump(true && false || true, !empty(""), isset($undefined), is_numeric("12.5e3"), is_numeric("abc"), "10" < "9", "10" < "9a", 1 <=> [], null < -1);
$m = [[1, 2], [3, 4]]; foreach ($m as [$p, $q]) echo $p * $q, " "; echo "\n";
echo ucfirst(gettype(1 <=> 2)), " ", max("apple", "banana"), " ", min(1, -1.5), " ", array_sum([1, 2.5]), " ", array_product([]), "\n";
$counter = (function () { $c = 0; return ['inc' => function () use (&$c) { return ++$c; }, 'get' => fn() => $c]; })();
$counter['inc'](); $counter['inc'](); echo $counter['get'](), "\n";
echo sprintf("%'010.3f|%-8.2e|%5.1s|%c|%%|%05d", 3.14159, 1234.5, "hello", 65, -42), "\n";
echo strtr("Hi all", ["Hi" => "Hello", "all" => "world"]), " ", strtr("abc", "ab", "xy"), " ", substr_count("hello hello", "ll"), " ", ucwords("a-b c", "-"), "\n";
print_r(array_map(null, [1, 2], ['a', 'b'])); print_r(array_fill_keys(['a', 'b'], 0)); print_r(array_pad([1], 3, 0)); print_r(array_merge_recursive(['a' => [1]], ['a' => [2], 'b' => 3]));
print_r(array_replace([1, 2, 3], [1 => 'b'])); print_r(array_walk($arr, function (&$v, $k) { $v = "$k:$v"; })); print_r($arr);
$stack = new SplStack(); $stack->push(1); $stack->push(2); echo $stack->pop(), $stack->top(), count($stack), "\n";
$q = new SplQueue(); $q->enqueue('a'); $q->enqueue('b'); echo $q->dequeue(), count($q), "\n";
$ao = new ArrayObject([3, 1, 2]); echo count($ao), " "; foreach ($ao as $k => $v) echo "$k=$v,"; echo "\n";
$gen = (function () { $received = []; while (count($received) < 3) $received[] = yield count($received); return $received; })();
foreach (range(1, 10) as $n) { if (!$gen->valid()) break; $gen->send("v$n"); } print_r($gen->getReturn());
abstract class Shape { abstract function area(); static function compare(Shape $a, Shape $b) { return $a->area() <=> $b->area(); } }
class Sq extends Shape { function __construct(private $s) {} function area() { return $this->s ** 2; } }
$shapes = [new Sq(3), new Sq(1), new Sq(2)]; usort($shapes, [Shape::class, 'compare']); echo $shapes[0]->area(), "\n";
usort($shapes, 'Shape::compare'); echo $shapes[2]->area(), "\n";
interface HasName { const PREFIX = "Mr. "; function name(): string; }
class Pn implements HasName { function name(): string { return self::PREFIX . "X"; } }
echo (new Pn)->name(), " ", Pn::PREFIX, " ", (new Pn) instanceof HasName ? "yes" : "no", "\n";
class St { public static $n = 0; public static function inc() { return ++static::$n; } }
St::inc(); St::inc(); echo St::$n, "\n";
$o = new stdClass; $o->a = 1; $o->list[] = 5; $o->{'b c'} = 2; print_r($o); echo json_encode($o), "\n";
$cast = (array)$o; echo count($cast), " ", ((object)['x' => 1])->x, "\n";
echo str_word_count("Hello World again"), " ", ucwords(str_replace('_', ' ', 'snake_case_name')), " ", lcfirst("ABC"), "\n";
echo json_encode(['float' => 10.0, 'neg' => -0.5, 'big' => 1.0e20, 'uni' => "ü", 'esc' => "a\"b\\c/d\n"]), "\n";
echo json_encode("ü", JSON_UNESCAPED_UNICODE), json_encode(3.0, JSON_PRESERVE_ZERO_FRACTION), json_encode([]), json_encode([1 => 1]), json_encode((object)[]), "\n";
var_dump(json_decode('"\u00fc"'), json_decode('12345678901234567890'), json_decode('{"a":{"b":[]}}', true), json_decode('invalid'), json_last_error_msg());
echo "end\n";
