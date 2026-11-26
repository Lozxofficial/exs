// release: 8
// What javac makes for Java 8: StringBuilder concatenation, synthetic
// accessors for private members of inner classes, $SwitchMap$ classes for enum
// switches, string switches on hash codes, lambdas and default methods. The
// host test also compiles this file for every release from 8 to 25.
import java.util.*;
import java.util.function.*;
import java.util.stream.*;

public class Java8 {
    private int secret = 41;
    private static String tag = "t";

    enum Color { RED, GREEN, BLUE }

    interface Greeter {
        String name();

        default String greet() {
            return "Hello, " + name() + "!";
        }

        static Greeter of(final String n) {
            return new Greeter() {
                public String name() {
                    return n;
                }
            };
        }
    }

    class Inner {
        int peek() {
            return ++secret; // a private field of the outer class
        }
    }

    static class Counter implements AutoCloseable {
        private final String id;
        private int n;

        Counter(String id) {
            this.id = id;
        }

        private void bump() {
            n++;
        }

        public void close() {
            System.out.println("closed " + id + " at " + n);
        }
    }

    static String color(Color c) {
        switch (c) {
        case RED: return "warm";
        case GREEN:
        case BLUE: return "cool";
        default: return "?";
        }
    }

    static int word(String s) {
        switch (s) {
        case "one": return 1;
        case "two": return 2;
        case "Aa": return 3; // the same hash code as "BB"
        case "BB": return 4;
        default: return -1;
        }
    }

    static int sum(int... xs) {
        int t = 0;
        for (int x : xs) t += x;
        return t;
    }

    static <T extends Comparable<T>> T max(List<T> xs) {
        T best = null;
        for (T x : xs)
            if (best == null || x.compareTo(best) > 0) best = x;
        return best;
    }

    public static void main(String[] args) throws Exception {
        Java8 outer = new Java8();
        Java8.Inner in = outer.new Inner();
        System.out.println("inner " + in.peek() + " " + outer.secret + " " + tag);

        for (Color c : Color.values()) System.out.print(c + "=" + color(c) + " ");
        System.out.println();
        System.out.println(word("one") + " " + word("two") + " " + word("Aa") + " " + word("BB") + " " + word("x"));

        Greeter g = Greeter.of("Java 8");
        System.out.println(g.greet());
        Greeter lam = () -> "lambda";
        System.out.println(lam.greet());

        Counter c1 = new Counter("a");
        try (Counter c = c1) {
            c.bump();
            c.bump();
        }

        List<String> words = new ArrayList<String>(Arrays.asList("pear", "fig", "apple", "kiwi", "banana"));
        Collections.sort(words, new Comparator<String>() {
            public int compare(String a, String b) {
                return a.length() != b.length() ? a.length() - b.length() : a.compareTo(b);
            }
        });
        System.out.println(words + " max=" + max(words));
        words.sort(Comparator.comparing(String::length).reversed().thenComparing(Function.identity()));
        System.out.println(words);

        Map<Integer, List<String>> byLen = new TreeMap<Integer, List<String>>();
        for (String w : words) byLen.computeIfAbsent(w.length(), k -> new ArrayList<String>()).add(w);
        System.out.println(byLen);
        System.out.println(words.stream().filter(w -> w.contains("a")).map(String::toUpperCase)
                .collect(Collectors.joining(",", "[", "]")));
        System.out.println(IntStream.rangeClosed(1, 5).map(x -> x * x).sum() + " " + sum() + " " + sum(1, 2, 3));
        Optional<String> first = words.stream().filter(w -> w.startsWith("k")).findFirst();
        System.out.println(first.orElse("none") + " " + first.isPresent());

        final int[] total = {0};
        Runnable r = () -> total[0] += 10;
        r.run();
        r.run();
        BiFunction<Integer, Integer, Integer> add = Integer::sum;
        Supplier<List<String>> mk = ArrayList::new;
        List<String> made = mk.get();
        made.add("x");
        System.out.println(total[0] + " " + add.apply(2, 3) + " " + made);

        StringBuilder sb = new StringBuilder();
        outer:
        for (int i = 0; i < 5; i++) {
            for (int j = 0; j < 5; j++) {
                if (j > i) continue outer;
                if (i == 4) break outer;
                sb.append(i * j);
            }
        }
        System.out.println(sb);
        char ch = 'a';
        ch += 2;
        long big = Integer.MAX_VALUE + 1L;
        System.out.println(ch + " " + big + " " + (byte) 200 + " " + (5 / 2.0) + " " + 7 % -3);

        Object o = new int[] {3, 1, 2};
        if (o instanceof int[]) {
            int[] a = (int[]) o;
            Arrays.sort(a);
            System.out.println(Arrays.toString(a));
        }
        try {
            Object s = "str";
            Integer bad = (Integer) s;
            System.out.println(bad);
        } catch (ClassCastException e) {
            System.out.println("CCE");
        }
        Iterator<String> it = words.iterator();
        while (it.hasNext())
            if (it.next().length() > 4) it.remove();
        System.out.println(words);
    }
}
