<?php
$x = [1];
echo $x[5] ?? "default", "\n";
echo @$x[9], "|\n";
echo $x[5];
echo $undef;
echo "5 apples" + 3, "\n";
$s = "abc"; echo $s[10] ?? "none", "\n";
function risky($n) { if ($n > 2) throw new LogicException("too big: $n"); return risky($n + 1); }
try { risky(0); } catch (Exception $e) { echo $e->getTraceAsString(), "\n"; echo $e, "\n"; }
class Svc { function run(array $items) { return array_map(fn($i) => $this->one($i), $items); } private function one($i) { if ($i == 2) throw new DomainException("no two"); return $i; } static function make() { return new static; } }
try { Svc::make()->run([1, 2, 3]); } catch (Exception $e) { echo get_class($e), " at line ", $e->getLine(), "\n", $e->getTraceAsString(), "\n"; }
function a($s, $f = 1.5, ...$rest) { b(); }
function b() { throw new Exception("deep"); }
try { a("a long string argument here", 2.0, null, true, [1], new stdClass); } catch (Exception $e) { echo $e->getTraceAsString(), "\n"; }
register_shutdown_function(function () { echo "shutdown ran\n"; });
echo intdiv(10, 3), "\n";
risky(1);
echo "not reached\n";
