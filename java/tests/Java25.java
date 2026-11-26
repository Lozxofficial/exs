// release: 25
// Java 22 to 25: a compact source file with an instance main method and IO
// (JEP 512), module imports (JEP 511), statements before super() (JEP 513),
// unnamed variables (JEP 456), stream gatherers (JEP 485) and record patterns
// with primitive components, which javac 23 and later compile differently.
import module java.base;

record Point(double x, double y) {}

sealed interface Shape permits Circle, Box {}

record Circle(Point c, double r) implements Shape {}

record Box(Point a, Point b) implements Shape {}

class Base {
    final String label;

    Base(String label) {
        this.label = label;
        IO.println("Base(" + label + ")");
    }
}

class Checked extends Base {
    final int n;

    Checked(int n) {
        if (n < 0) throw new IllegalArgumentException("negative: " + n); // before super()
        String l = "n=" + n;
        this.n = n; // a field set before super() too
        super(l);
    }
}

String describe(Shape s) {
    return switch (s) {
        case Circle(Point(var x, _), double r) when r > 10 -> "big circle at x=" + x;
        case Circle(_, double r) -> "circle r=" + r;
        case Box(Point(double x1, double y1), Point(double x2, double y2)) -> "box " + Math.abs((x2 - x1) * (y2 - y1));
    };
}

int calls = 0;

void main() {
    IO.println("Hello from a compact source file");
    calls++;
    List<Shape> shapes = List.of(new Circle(new Point(1, 2), 3), new Circle(new Point(5, 0), 12),
            new Box(new Point(0, 0), new Point(2, 3)));
    for (Shape s : shapes) IO.println(describe(s));

    int count = 0;
    for (var _ : shapes) count++;
    try {
        Integer.parseInt("x");
    } catch (NumberFormatException _) {
        IO.println("not a number, " + count + " shapes");
    }
    Map<String, Integer> m = new TreeMap<>(Map.of("a", 1, "b", 2));
    m.forEach((k, _) -> IO.print(k + ";"));
    IO.println();

    IO.println(new Checked(3).label);
    try {
        new Checked(-1);
    } catch (IllegalArgumentException e) {
        IO.println(e.getMessage());
    }

    var nums = Stream.iterate(1, i -> i + 1).limit(7).toList();
    IO.println(nums.stream().gather(Gatherers.windowFixed(3)).toList());
    IO.println(nums.stream().gather(Gatherers.windowSliding(3)).toList());
    IO.println(Stream.of(1, 2).gather(Gatherers.windowSliding(5)).toList());
    IO.println(nums.stream().gather(Gatherers.fold(() -> "", (a, b) -> a + b)).findFirst().get());
    IO.println(nums.stream().gather(Gatherers.scan(() -> 0, Integer::sum)).toList());
    IO.println(nums.stream().gather(Gatherers.mapConcurrent(4, i -> i * i)).toList());
    Gatherer<Integer, ?, Integer> evens = Gatherer.of((_, e, down) -> e % 2 != 0 || down.push(e));
    Gatherer<Integer, ?, Integer> firstTwo = Gatherer.ofSequential(() -> new int[1],
            (st, e, down) -> st[0]++ < 2 && down.push(e));
    IO.println(nums.stream().gather(evens.andThen(firstTwo)).toList());
    IO.println(Stream.iterate(1, i -> i + 1).gather(firstTwo).toList() + " (from an endless stream)");

    var seq = new ArrayList<>(List.of(1, 2, 3));
    IO.println(seq.reversed() + " " + seq.getFirst() + " " + seq.getLast() + " " + Math.clamp(15, 0, 10)
            + " " + new StringBuilder().repeat("ab", 3));
    String who = IO.readln("Name? ");
    IO.println("Hi, " + who + "! java.version " + System.getProperty("java.specification.version")
            + ", Runtime.version " + Runtime.version().feature() + ", calls " + calls);
    IO.println(IO.readln() + " then " + IO.readln());
}
