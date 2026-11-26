// release: 11
// Java 9 to 11: private interface methods, nest mates reaching each other's
// private members directly, var (in lambdas too), immutable collections and
// the string methods added since Java 8.
import java.util.*;
import java.util.function.*;
import java.util.stream.*;

public class Java11 {
    interface Shape {
        double area();

        default String describe() {
            return label() + " " + fmt(area());
        }

        private String label() {
            return getClass().getSimpleName().toLowerCase();
        }

        private static String fmt(double d) {
            return String.valueOf(Math.round(d * 100) / 100.0);
        }
    }

    static class Circle implements Shape {
        private final double r;

        Circle(double r) {
            this.r = r;
        }

        public double area() {
            return Math.PI * r * r;
        }
    }

    static class Sq implements Shape {
        private final double s;

        Sq(double s) {
            this.s = s;
        }

        public double area() {
            return s * s;
        }
    }

    private int hidden = 7;

    class Peer {
        private int mine = 5;

        int both() {
            return hidden + mine;
        }
    }

    public static void main(String[] args) {
        var shapes = List.of(new Circle(1), new Sq(2));
        for (var s : shapes) System.out.println(s.describe());
        var outer = new Java11();
        var p = outer.new Peer();
        System.out.println(p.both() + " " + p.mine);

        BiFunction<Integer, Integer, Integer> mul = (var a, var b) -> a * b;
        System.out.println(mul.apply(6, 7));

        System.out.println("ab".repeat(3) + "|" + "  pad  ".strip() + "|" + "  pad  ".stripLeading() + "|"
                + "  pad  ".stripTrailing() + "|" + "   ".isBlank() + "|" + "".isBlank());
        System.out.println("a\nb\r\nc".lines().map(String::toUpperCase).collect(Collectors.toList()));
        var m = Map.of("k", 1);
        var set = Set.copyOf(List.of(3, 3, 3));
        System.out.println(m + " " + set + " " + List.copyOf(new ArrayList<>(List.of(1, 2))));
        try {
            List.of(1).add(2);
        } catch (UnsupportedOperationException e) {
            System.out.println("immutable");
        }
        System.out.println(Optional.empty().isEmpty() + " " + Optional.of(4).stream().count());
        System.out.println(Stream.of("a", "", "b").filter(Predicate.not(String::isEmpty)).collect(Collectors.toUnmodifiableList()));
        System.out.println(Stream.iterate(1, x -> x < 50, x -> x * 3).map(String::valueOf).collect(Collectors.joining(" ")));
        System.out.println(IntStream.of(1, 2, 3, 4, 5, 1).takeWhile(x -> x < 4).boxed().collect(Collectors.toList()) + " "
                + IntStream.of(1, 2, 3, 4, 5, 1).dropWhile(x -> x < 4).boxed().collect(Collectors.toList()));
        String name = "nest";
        int n = 3;
        System.out.println(name + "-" + n + "-" + 2.5 + "-" + 'c' + "-" + true + "-" + null);
        var sb = new StringBuilder("abc");
        System.out.println(sb.compareTo(new StringBuilder("abd")) + " " + Objects.requireNonNullElse(null, "dflt"));
    }
}
