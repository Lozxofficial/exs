<?php
function fact(int $n): int { return $n <= 1 ? 1 : $n * fact($n - 1); }
echo fact(20), "\n";
function fib() { [$a, $b] = [0, 1]; while (true) { yield $a; [$a, $b] = [$b, $a + $b]; } }
foreach (fib() as $i => $f) { if ($i >= 10) break; echo $f, " "; }
echo "\n";
function kv() { yield 'a' => 1; yield 'b' => 2; $x = yield; echo "got $x\n"; return 99; }
$g = kv(); foreach ($g as $k => $v) echo "$k=$v\n";
$g = kv(); $g->current(); $g->next(); $g->next(); $g->send("hi"); echo $g->getReturn(), "\n";
function inner() { yield 1; yield 2; return 3; }
function outer() { $r = yield from inner(); yield $r; yield from [10, 20]; }
foreach (outer() as $k => $v) echo "$k:$v ";
echo "\n";
function addAll(...$nums) { return array_sum($nums); }
echo addAll(1, 2, 3), " ", addAll(...[4, 5]), "\n";
function refInc(&$x) { $x++; }
$v = 1; refInc($v); refInc($v); echo $v, "\n";
function defaults($a, $b = 2, $c = [1]) { return "$a-$b-" . count($c); }
echo defaults(1), " ", defaults(1, 3), " ", defaults(c: [1, 2, 3], a: 0), "\n";
$mul = function ($x) use (&$factor) { return $x * $factor; };
$factor = 3; echo $mul(5), "\n";
$counter = function () { static $n = 0; return ++$n; };
echo $counter(), $counter(), $counter(), "\n";
$compose = fn($f, $g) => fn($x) => $f($g($x));
$inc = fn($x) => $x + 1; $dbl = fn($x) => $x * 2;
echo $compose($inc, $dbl)(5), "\n";
$strlen = strlen(...); echo $strlen("hello"), "\n";
echo implode(",", array_map(fn($x) => $x ** 2, range(1, 5))), "\n";
echo implode(",", array_filter([1, 0, 2, null, 3, '', 'a'])), "\n";
var_dump(array_filter(['a' => 1, 'b' => 2, 'c' => 3], fn($k) => $k != 'b', ARRAY_FILTER_USE_KEY));
echo array_reduce([1, 2, 3, 4], fn($c, $i) => $c + $i, 10), "\n";
try { throw new InvalidArgumentException("bad arg", 42); }
catch (RuntimeException $e) { echo "wrong\n"; }
catch (LogicException $e) { echo get_class($e), ": ", $e->getMessage(), " ", $e->getCode(), " line ", $e->getLine(), "\n"; }
finally { echo "finally\n"; }
function thrower() { try { throw new Exception("inner"); } finally { echo "cleanup\n"; } }
try { thrower(); } catch (Exception $e) { echo "caught ", $e->getMessage(), "\n"; }
function retfin() { try { return "try"; } finally { echo "fin runs\n"; } }
echo retfin(), "\n";
class MyEx extends Exception { public function __construct($m, private $extra = "x") { parent::__construct($m); } function extra() { return $this->extra; } }
try { throw new MyEx("custom", "data"); } catch (MyEx $e) { echo $e->getMessage(), " ", $e->extra(), "\n"; }
try { $p = new Exception("prev"); throw new RuntimeException("outer", 0, $p); } catch (Exception $e) { echo $e->getPrevious()->getMessage(), "\n"; }
try { intdiv(1, 0); } catch (DivisionByZeroError $e) { echo $e->getMessage(), "\n"; }
try { echo 1 % 0; } catch (DivisionByZeroError $e) { echo $e->getMessage(), "\n"; }
try { echo match(5) { 1 => 'a' }; } catch (\UnhandledMatchError $e) { echo $e->getMessage(), "\n"; }
try { undefined_fn(); } catch (Error $e) { echo $e->getMessage(), "\n"; }
try { (new stdClass)->nope(); } catch (Error $e) { echo $e->getMessage(), "\n"; }
try { fact(); } catch (ArgumentCountError $e) { echo get_class($e), "\n"; }
echo match(true) { 5 > 3 => "yes", default => "no" }, "\n";
$x = 3;
switch ($x) { case 1: echo "one"; break; case 3: echo "three"; case 4: echo "four"; break; default: echo "def"; }
echo "\n";
for ($i = 0, $j = 10; $i < $j; $i += 3, $j--) echo "$i,$j ";
echo "\n";
$i = 0; do { echo $i; } while (++$i < 5); echo "\n";
foreach ([1, 2, 3, 4, 5, 6] as $n) { if ($n % 2) continue; if ($n > 5) break; echo $n; }
echo "\n";
foreach ([1, 2] as $a) { foreach ([1, 2, 3] as $b) { if ($b == 2) continue 2; echo "$a$b "; } }
echo "\n";
$arr = [1, 2, 3]; foreach ($arr as &$val) $val *= 10; unset($val); print_r($arr);
$data = ['x' => ['y' => ['z' => 1]]]; $data['x']['y']['w'] = 2; $data['new'][] = 5; echo json_encode($data), "\n";
$s = 'abc'; $s .= 'def'; echo strtoupper($s), " ", ucfirst("hello world"), " ", ucwords("hello big world"), "\n";
echo str_pad("5", 3, "0", STR_PAD_LEFT), " ", str_pad("x", 5, "-", STR_PAD_BOTH), " ", strrev("abc"), " ", substr("hello", 1, 3), " ", substr("hello", -3), "\n";
echo strpos("hello", "l"), " ", strrpos("hello", "l"), " ", var_export(strpos("hello", "z"), true), " ", str_contains("haystack", "st") ? "y" : "n", "\n";
echo str_replace(['a', 'b'], ['1', '2'], "aabbcc"), " ", preg_replace('/\d+/', '#', "a1b22c333"), " ", preg_match('/(\w+)@(\w+)\.com/', "me@site.com", $m), " ", $m[2], "\n";
preg_match_all('/\d/', "a1b2c3", $mm); echo implode("", $mm[0]), "\n";
print_r(preg_split('/[\s,]+/', "a, b  c,d")); 
echo preg_replace_callback('/\d+/', fn($m) => $m[0] * 2, "1 2 3"), "\n";
print_r(explode(",", "a,b,,c")); print_r(str_split("abcdef", 4));
echo implode(" ", array_reverse([1, 2, 3])), " ", implode(",", array_slice([1, 2, 3, 4, 5], 1, 3)), " ", implode(",", array_unique([1, 2, 2, 3, 1])), "\n";
$a = [5, 3, 8, 1]; sort($a); echo implode(",", $a), " "; rsort($a); echo implode(",", $a), "\n";
$h = ['b' => 2, 'a' => 3, 'c' => 1]; asort($h); print_r($h); ksort($h); print_r($h); arsort($h); print_r($h);
print_r(array_count_values(['a', 'b', 'a'])); print_r(array_combine(['x', 'y'], [1, 2])); print_r(array_flip(['a', 'b']));
print_r(array_merge([1, 2], ['a' => 1], [3])); print_r([1, 2] + [5, 6, 7]); print_r(array_diff([1, 2, 3, 4], [2, 4])); print_r(array_intersect_key(['a' => 1, 'b' => 2], ['a' => 0]));
print_r(array_column([['id' => 1, 'n' => 'a'], ['id' => 2, 'n' => 'b']], 'n', 'id')); print_r(array_chunk([1, 2, 3, 4, 5], 2));
echo array_search(3, [1, 2, 3]), " ", in_array("2", [1, 2, 3], true) ? "y" : "n", " ", array_key_last([1, 2, 3]), "\n";
$st = [1, 2]; array_push($st, 3, 4); echo array_pop($st), array_shift($st), count($st), "\n"; array_unshift($st, 0); print_r($st);
$sp = [1, 2, 3, 4, 5]; $removed = array_splice($sp, 1, 2, ['x', 'y', 'z']); print_r($sp); print_r($removed);
echo str_word_count("The quick brown fox"), " ", ucwords(strtolower("JOHN O'REILLY")), " ", wordwrap("The quick brown fox sat over the lazy dog", 15, "\n", true), "\n";
echo sprintf('%06.2f', 3.14159), " ", sprintf("%'.10d|%-10s|", 42, "left"), " ", vsprintf("%d-%d", [1, 2]), "\n";
echo date("Y-m-d", 0), " ", date("D, d M Y H:i:s", 86400 * 365), " ", mktime(0, 0, 0, 1, 1, 2000), " ", date("N jS F y, g:i a", 951782400), "\n";
echo md5("hello"), " ", sha1("abc"), " ", crc32("The quick brown fox jumped over the lazy dog."), " ", base64_encode("Hello, World!"), " ", base64_decode("SGk="), "\n";
echo json_encode(["a" => 1.0, "b" => "é", "c" => [], "d" => new stdClass, "e" => 0.1]), "\n";
var_dump(json_decode("[1, 2.0, \"x\", true, null]"));
$o = json_decode('{"a":{"b":2}}'); echo $o->a->b, "\n";
echo serialize([1, "a" => true, 2.5]), "\n"; print_r(unserialize(serialize(["x" => [1, 2]])));
echo strcmp("a", "b"), strcmp("b", "a"), strcmp("a", "a"), " ", strnatcmp("img12", "img10"), " ", similar_text("World", "Word"), " ", levenshtein("kitten", "sitting"), " ", soundex("Robert"), "\n";
echo htmlspecialchars("<a href='x'>T&C</a>"), " ", strip_tags("<b>bold</b> text"), " ", nl2br("a\nb"), " ", addslashes("O'Re\"il"), "\n";
echo ltrim("  xx  "), "|", rtrim("xx\n"), "|", trim("--x--", "-"), "|", chr(65), ord("a"), " ", dechex(255), " ", bindec("1010"), " ", base_convert("ff", 16, 2), "\n";
echo mb_strlen("héllo"), " ", strlen("héllo"), " ", mb_substr("héllo", 1, 3), " ", mb_strtoupper("héllo"), " ", ucfirst("élan"), "\n";
