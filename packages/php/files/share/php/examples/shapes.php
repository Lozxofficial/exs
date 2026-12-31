<?php
// Classes, interfaces, enums, match and sorting.
interface Shape { public function area(): float; }

enum Color: string {
    case Red = 'red';
    case Green = 'green';
    public function label(): string { return ucfirst($this->value); }
}

abstract class Base implements Shape {
    public function __construct(protected Color $color) {}
    abstract public function name(): string;
    public function __toString(): string {
        return sprintf("%-8s %-6s %8.2f", $this->name(), $this->color->label(), $this->area());
    }
}

final class Circle extends Base {
    public function __construct(private float $r, Color $c = Color::Red) { parent::__construct($c); }
    public function name(): string { return "circle"; }
    public function area(): float { return M_PI * $this->r ** 2; }
}

final class Rect extends Base {
    public function __construct(private float $w, private float $h, Color $c = Color::Green) { parent::__construct($c); }
    public function name(): string { return $this->w == $this->h ? "square" : "rect"; }
    public function area(): float { return $this->w * $this->h; }
}

$shapes = [new Circle(1.5), new Rect(2, 3), new Rect(2, 2, Color::Red), new Circle(0.5, Color::Green)];
usort($shapes, fn(Shape $a, Shape $b) => $b->area() <=> $a->area());
foreach ($shapes as $s) echo $s, "\n";

$total = array_sum(array_map(fn($s) => $s->area(), $shapes));
echo "total area: ", round($total, 2), "\n";
$size = fn(float $a) => match (true) { $a > 5 => "big", $a > 1 => "medium", default => "small" };
echo implode(", ", array_map(fn($s) => $s->name() . " is " . $size($s->area()), $shapes)), "\n";
