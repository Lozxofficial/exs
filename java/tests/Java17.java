// release: 17
// Java 12 to 17: switch expressions, text blocks, records, sealed types and
// pattern matching for instanceof, as javac 17's class files have them.
import java.util.*;
import java.util.stream.*;

public class Java17 {
    sealed interface Expr permits Num, Add, Mul {}

    record Num(int v) implements Expr {}

    record Add(Expr l, Expr r) implements Expr {}

    record Mul(Expr l, Expr r) implements Expr {}

    static int eval(Expr e) {
        if (e instanceof Num n) return n.v();
        if (e instanceof Add a) return eval(a.l()) + eval(a.r());
        if (e instanceof Mul m && m.l() != null) return eval(m.l()) * eval(m.r());
        throw new IllegalStateException();
    }

    enum Day { MON, TUE, SAT, SUN }

    static String kind(Day d) {
        return switch (d) {
            case SAT, SUN -> "weekend";
            default -> {
                String s = "week";
                yield s + "day";
            }
        };
    }

    record Range(int lo, int hi) {
        Range {
            if (lo > hi) throw new IllegalArgumentException(lo + " > " + hi);
        }

        int length() {
            return hi - lo;
        }
    }

    public static void main(String[] args) {
        Expr e = new Add(new Num(2), new Mul(new Num(3), new Num(4)));
        System.out.println(e + " = " + eval(e));
        System.out.println(Arrays.stream(Day.values()).map(Java17::kind).collect(Collectors.joining(",")));
        var r = new Range(3, 10);
        System.out.println(r + " " + r.length() + " " + r.equals(new Range(3, 10)) + " " + (r.hashCode() == new Range(3, 10).hashCode()));
        try {
            new Range(5, 1);
        } catch (IllegalArgumentException x) {
            System.out.println("bad range: " + x.getMessage());
        }
        String block = """
            {
              "name": "exs",
              "java": %d
            }""".formatted(17);
        System.out.println(block);
        int code = switch ("b") {
            case "a" -> 1;
            case "b" -> 2;
            default -> 0;
        };
        System.out.println(code + " " + Stream.of(3, 1, 2).sorted().toList() + " " + "x".indent(2).replace("\n", "$"));
        Object o = 42;
        if (!(o instanceof Integer i)) throw new AssertionError();
        System.out.println(i + 1);
    }
}
