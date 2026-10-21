import java.util.*;

// Records, sealed types, pattern switch, enums, text blocks, var, strings.
public class Lang {
    sealed interface Shape permits Circle, Square, Rect {}
    record Circle(double r) implements Shape {}
    record Square(double side) implements Shape {}
    record Rect(double w, double h) implements Shape {}
    record Point(int x, int y) {
        Point {
            if (x < 0) throw new IllegalArgumentException("x < 0: " + x);
        }
        Point scale(int k) { return new Point(x * k, y * k); }
    }
    enum Planet {
        MERCURY(3.303e+23, 2.4397e6), EARTH(5.976e+24, 6.37814e6);
        final double mass, radius;
        Planet(double mass, double radius) { this.mass = mass; this.radius = radius; }
        double gravity() { return 6.67300E-11 * mass / (radius * radius); }
    }
    enum Op {
        ADD { int apply(int a, int b) { return a + b; } },
        MUL { int apply(int a, int b) { return a * b; } };
        abstract int apply(int a, int b);
    }
    interface Greeter { default String greet(String n) { return "Hello, " + n; } }
    static class Polite implements Greeter {
        public String greet(String n) { return Greeter.super.greet(n) + ", nice to meet you"; }
    }

    static double area(Shape s) {
        return switch (s) {
            case Circle c -> Math.PI * c.r() * c.r();
            case Square sq -> sq.side() * sq.side();
            case Rect(double w, double h) when w == h -> -1;
            case Rect(var w, var h) -> w * h;
        };
    }

    static String describe(Object o) {
        return switch (o) {
            case null -> "null!";
            case Integer i when i > 100 -> "big int " + i;
            case Integer i -> "int " + i;
            case Long l -> "long " + l;
            case String s when s.isEmpty() -> "empty string";
            case String s -> "string " + s.length();
            case int[] arr -> "int array " + arr.length;
            case Point(int x, int y) when x == y -> "diagonal point " + x;
            case Point p -> "point " + p;
            case Planet pl -> "planet " + pl.name().toLowerCase();
            default -> "other " + o.getClass().getSimpleName();
        };
    }

    static String day(int d) {
        switch (d) {
            case 1: case 7: return "weekend";
            case 2: return "monday";
            default: return "weekday";
        }
    }

    static int strSwitch(String s) {
        return switch (s) {
            case "one" -> 1;
            case "two" -> 2;
            case "Aa", "BB" -> 99; // same hash code
            default -> { int n = s.length(); yield -n; }
        };
    }

    static int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

    public static void main(String[] args) throws Exception {
        List<Shape> shapes = List.of(new Circle(1), new Square(2), new Rect(2, 3), new Rect(4, 4));
        for (Shape s : shapes) System.out.println(s + " area=" + area(s));
        Object[] things = {null, 5, 500, 7L, "", "hello", new int[3], new Point(2, 2), new Point(1, 2),
                           Planet.EARTH, 3.5, new StringBuilder("sb")};
        for (Object o : things) System.out.println(describe(o));
        Point p = new Point(3, 4);
        System.out.println(p + " " + p.scale(2) + " " + p.equals(new Point(3, 4)) + " " + (p.hashCode() == new Point(3, 4).hashCode()));
        try {
            new Point(-1, 0);
        } catch (IllegalArgumentException e) {
            System.out.println("caught: " + e.getMessage());
        }
        for (Planet pl : Planet.values()) System.out.printf("%s %.2f%n", pl, pl.gravity());
        System.out.println(Planet.valueOf("EARTH").ordinal() + " " + Op.ADD.apply(3, 4) + " " + Op.MUL.apply(3, 4) + " " + Op.MUL.getClass() + " " + Op.MUL.getDeclaringClass());
        for (int d = 1; d <= 7; d++) System.out.print(day(d) + (d < 7 ? "," : "\n"));
        for (String s : new String[]{"one", "two", "Aa", "BB", "three"}) System.out.print(strSwitch(s) + " ");
        System.out.println();
        String tb = """
            Hello,
              "text" block\tTab
            end \
            joined
            """;
        System.out.print(tb);
        var list = new ArrayList<String>();
        list.add("x");
        var it = list.iterator();
        System.out.println(it.next() + " " + new Polite().greet("Ann"));
        System.out.println(fib(20));
        // strings
        String s = "  The Quick Brown Fox  ";
        System.out.println("[" + s.strip() + "][" + s.trim().toUpperCase() + "][" + s.isBlank() + "][" + "ab".repeat(3) + "]");
        System.out.println(String.join("|", "a", "b", "c") + " " + "a,b,,c,".split(",").length + " " + Arrays.toString("a1b22c333".split("\\d+")));
        System.out.println("hello".chars().sum() + " " + "Mississippi".replace("ss", "SS") + " " + "abc".compareTo("abd") + " " + "x".formatted());
        System.out.println("%d-%s-%5.1f|%-6s|%06d|%x|%o|%e|%,d".formatted(42, "z", 3.14159, "ab", 42, 255, 8, 12345.678, 1234567));
        System.out.println("line1\nline2\r\nline3".lines().count() + " " + "  indent".indent(2).replace("\n", "$") + " " + "TeSt".equalsIgnoreCase("test"));
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < 5; i++) sb.append(i).append(',');
        sb.setLength(sb.length() - 1);
        System.out.println(sb.reverse() + " " + sb.indexOf("3") + " " + sb.insert(0, "<").append('>'));
        // numbers
        System.out.println(Integer.MAX_VALUE + 1 + " " + Long.MIN_VALUE + " " + (byte) 200 + " " + (char) 65 + " " + (int) 3.99 + " " + (int) -3.99 + " " + (long) 1e30 + " " + (int) Double.NaN);
        System.out.println(0.1 + 0.2 + " " + 1.0 / 3 + " " + 100.0 + " " + 1e21 + " " + 1e-5 + " " + 123456789.0 + " " + (float) 0.1 + " " + 1.0f / 3 + " " + Double.MIN_VALUE + " " + Float.MAX_VALUE);
        System.out.println(Integer.toBinaryString(42) + " " + Integer.toHexString(-1) + " " + Long.toString(255, 16) + " " + Integer.parseInt("-123") + " " + Integer.bitCount(255) + " " + Integer.reverse(1) + " " + Long.numberOfTrailingZeros(64));
        System.out.println(Math.floorMod(-7, 3) + " " + (-7 % 3) + " " + Math.floorDiv(-7, 3) + " " + Math.abs(-2.5) + " " + Math.round(2.5) + " " + Math.round(-2.5) + " " + Math.sqrt(2) + " " + Math.pow(2, 10) + " " + Math.max(1, 2));
        System.out.println(Double.compare(0.0, -0.0) + " " + Double.isNaN(0.0 / 0) + " " + (0.0 / 0 == 0.0 / 0) + " " + Double.parseDouble("1.5e3") + " " + Integer.valueOf(127) .equals(127) + " " + Character.isDigit('7') + " " + Character.toUpperCase('q') + " " + Character.getNumericValue('z'));
        int[] arr = {5, 3, 9, 1, 7};
        Arrays.sort(arr);
        System.out.println(Arrays.toString(arr) + " " + Arrays.binarySearch(arr, 7) + " " + Arrays.stream(arr).sum());
        int[][] grid = new int[3][4];
        grid[1][2] = 5;
        System.out.println(Arrays.deepToString(grid));
        // exceptions
        try {
            Object o = "str";
            Integer i = (Integer) o;
        } catch (ClassCastException e) {
            System.out.println("CCE " + (e.getMessage() != null));
        }
        try {
            int[] a = new int[2];
            a[5] = 1;
        } catch (ArrayIndexOutOfBoundsException e) {
            System.out.println(e.getMessage());
        }
        try {
            System.out.println(10 / (args.length));
        } catch (ArithmeticException e) {
            System.out.println(e);
        }
        try {
            String n = null;
            n.length();
        } catch (NullPointerException e) {
            System.out.println("NPE");
        }
        try {
            throw new IllegalStateException("outer", new RuntimeException("inner"));
        } catch (RuntimeException e) {
            System.out.println(e + " caused by " + e.getCause());
        } finally {
            System.out.println("finally");
        }
        try (AutoCloseable a = () -> System.out.println("closed a"); AutoCloseable b = () -> System.out.println("closed b")) {
            System.out.println("in try");
        }
        // labeled loops, ternaries, bit ops
        outer:
        for (int i = 0; i < 5; i++) {
            for (int j = 0; j < 5; j++) {
                if (j == 3) continue outer;
                if (i == 3) break outer;
                System.out.print(i * j);
            }
        }
        System.out.println();
        int x = 0b1011_0110;
        System.out.println((x >>> 2) + " " + (x << 3) + " " + (-x >> 1) + " " + (-x >>> 28) + " " + (x ^ 0xFF) + " " + ~x + " " + (5L << 40));
        char c = 'a';
        c += 2;
        short sh = 10;
        sh *= 300;
        System.out.println(c + " " + sh + " " + (c + 1) + " " + (char) (c + 1));
        Object o = new Object() { public String toString() { return "anon"; } };
        System.out.println(o + " " + new int[0].getClass().getName() + " " + String[].class.getSimpleName() + " " + Lang.class.getName() + " " + Point.class.getSimpleName() + " " + int.class);
        System.out.println(Objects.hash(1, 2, 3) + " " + "abc".hashCode() + " " + List.of(1, 2).hashCode() + " " + Boolean.hashCode(true) + " " + Double.hashCode(1.5) + " " + Long.hashCode(1L << 40));
        Integer a1 = 127, a2 = 127, b1 = 1000, b2 = 1000;
        System.out.println((a1 == a2) + " " + b1.equals(b2) + " " + (b1.intValue() == b2));
    }
}
