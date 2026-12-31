<?php
interface Shape { const SIDES = 0; public function area(): float; }
abstract class Base implements Shape {
    protected static int $count = 0;
    public function __construct(protected string $name) { static::$count++; self::log("made $name"); }
    abstract public function area(): float;
    public static function count(): int { return static::$count; }
    private static function log($m) { echo "[log] $m\n"; }
    public function __toString(): string { return sprintf("%s(%.2f)", $this->name, $this->area()); }
    public function describe() { return static::class . " " . $this; }
}
class Circle extends Base {
    const SIDES = 1;
    public function __construct(private float $r) { parent::__construct("circle"); }
    public function area(): float { return M_PI * $this->r ** 2; }
}
final class Rect extends Base {
    public function __construct(public float $w = 1, public float $h = 1) { parent::__construct("rect"); }
    public function area(): float { return $this->w * $this->h; }
}
$shapes = [new Circle(2), new Rect(3, 4), new Rect(h: 5)];
foreach ($shapes as $s) echo $s->describe(), " sides=", $s::SIDES, "\n";
echo Base::count(), " ", count($shapes), "\n";
usort($shapes, fn($a, $b) => $a->area() <=> $b->area());
echo implode(", ", array_map('strval', $shapes)), "\n";
var_dump($shapes[0] instanceof Shape, $shapes[0] instanceof Circle);
var_dump(new Rect(2, 3));
print_r(new Rect(2, 3)); echo "\n";

trait Greets { public $greeting = "Hello"; public function greet() { return "$this->greeting from " . self::class . " " . $this->who(); } abstract function who(); }
class Person { use Greets; function __construct(public $n) {} function who() { return $this->n; } }
echo (new Person("Ann"))->greet(), "\n";

class Magic {
    private $data = [];
    public function __get($k) { echo "get $k\n"; return $this->data[$k] ?? null; }
    public function __set($k, $v) { echo "set $k\n"; $this->data[$k] = $v; }
    public function __isset($k) { return isset($this->data[$k]); }
    public function __unset($k) { unset($this->data[$k]); }
    public function __call($m, $a) { return "$m(" . implode(",", $a) . ")"; }
    public static function __callStatic($m, $a) { return "static $m"; }
    public function __invoke($x) { return $x * 2; }
}
$m = new Magic; $m->foo = 5; echo $m->foo, "\n"; var_dump(isset($m->foo), isset($m->bar)); unset($m->foo); var_dump(isset($m->foo));
echo $m->doIt(1, 2), " ", Magic::stat(), " ", $m(21), "\n";

enum Suit: string {
    case Hearts = 'H'; case Spades = 'S';
    public function color(): string { return match($this) { Suit::Hearts => 'Red', Suit::Spades => 'Black' }; }
    public static function fromChar($c) { return self::from($c); }
    const Wild = self::Spades;
}
echo Suit::Hearts->value, " ", Suit::Hearts->name, " ", Suit::from('S')->color(), " ", Suit::tryFrom('X') === null ? "null" : "x", " ", count(Suit::cases()), "\n";
var_dump(Suit::Hearts); var_dump(Suit::Hearts === Suit::fromChar('H')); var_dump(Suit::Wild);
enum Status { case Active; case Inactive; }
var_dump(Status::Active === Status::Active, Status::Active instanceof UnitEnum);

class Node2 { public $next = null; function __construct(public $v) {} }
$a = new Node2(1); $b = $a; $b->v = 2; echo $a->v, "\n"; $c = clone $a; $c->v = 3; echo $a->v, "\n";

class P { public function __clone() { echo "cloned\n"; } function __destruct() { echo "destruct P\n"; } }
$p = new P; $p2 = clone $p; unset($p); echo "after unset\n"; $p2 = null; echo "end\n";

abstract class Model { public static function create() { return new static(); } public function name() { return get_class($this); } }
class User extends Model {}
echo User::create()->name(), " ", get_parent_class(new User), "\n";
$cls = 'User'; $obj = new $cls; echo $obj->name(), " ", $obj::class, "\n";
$method = 'name'; echo $obj->$method(), " ", call_user_func([$obj, 'name']), " ", call_user_func('User::create')->name(), "\n";
echo json_encode(new Rect(1, 2)), "\n";
$anon = new class(5) { function __construct(public $x) {} function dbl() { return $this->x * 2; } };
echo $anon->dbl(), "\n";
class Counter implements Countable, IteratorAggregate, ArrayAccess {
    private $items = [];
    function count(): int { return count($this->items); }
    function getIterator(): Iterator { return new ArrayIterator($this->items); }
    function offsetExists($o): bool { return isset($this->items[$o]); }
    function offsetGet($o): mixed { return $this->items[$o]; }
    function offsetSet($o, $v): void { if ($o === null) $this->items[] = $v; else $this->items[$o] = $v; }
    function offsetUnset($o): void { unset($this->items[$o]); }
}
$c = new Counter; $c[] = "a"; $c['k'] = "b"; echo count($c), " ", $c['k'], " ", isset($c['z']) ? 'y' : 'n', "\n";
foreach ($c as $k => $v) echo "$k=$v ";
echo "\n";
static fn() => 1;
echo $obj?->name(), " ", null?->foo, "|\n";
