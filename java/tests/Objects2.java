import java.util.*;
import java.util.function.*;

// Classes: inheritance, interfaces, generics, inner and local classes,
// initialization order, exceptions and the garbage collector.
public class Objects2 {
    static StringBuilder log = new StringBuilder();
    static int counter;
    static { log.append("static-init "); }

    static abstract class Animal implements Comparable<Animal> {
        private static int created;
        protected final String name;
        { created++; }
        Animal(String name) { this.name = name; log.append("Animal(" + name + ") "); describe(); }
        abstract String sound();
        void describe() { log.append("describe:" + sound() + " "); }
        public int compareTo(Animal o) { return name.compareTo(o.name); }
        @Override public String toString() { return getClass().getSimpleName() + "[" + name + "]"; }
        static int created() { return created; }
    }
    static class Dog extends Animal {
        private String breed = "mutt";
        Dog(String n) { super(n); log.append("Dog breed=" + breed + " "); }
        Dog(String n, String b) { this(n); breed = b; }
        String sound() { return "woof(" + breed + ")"; }
    }
    static class Puppy extends Dog {
        Puppy(String n) { super(n, "pup"); }
        @Override String sound() { return "yip+" + super.sound(); }
    }
    static final class Cat extends Animal {
        Cat(String n) { super(n); }
        String sound() { return "meow"; }
    }
    interface Stack2<T> extends Iterable<T> {
        void push(T t);
        T pop();
        boolean isEmpty();
        static <T> Stack2<T> create() { return new Linked<>(); }
        default T peekOr(T other) { if (isEmpty()) return other; T t = pop(); push(t); return t; }
    }
    static class Linked<T> implements Stack2<T> {
        private class Node { T val; Node next; Node(T v, Node n) { val = v; next = n; } }
        private Node head;
        private int size;
        public void push(T t) { head = new Node(t, head); size++; }
        public T pop() { if (head == null) throw new NoSuchElementException("empty"); T v = head.val; head = head.next; size--; return v; }
        public boolean isEmpty() { return head == null; }
        public Iterator<T> iterator() {
            return new Iterator<T>() {
                Node cur = head;
                public boolean hasNext() { return cur != null; }
                public T next() { T v = cur.val; cur = cur.next; return v; }
            };
        }
    }
    class Inner { int get() { return counter * 10 + outerField; } }
    int outerField = 7;
    static <T extends Comparable<? super T>> T maxOf(List<? extends T> xs) {
        T best = null;
        for (T x : xs) if (best == null || x.compareTo(best) > 0) best = x;
        return best;
    }
    static int sum(int... xs) { int s = 0; for (int x : xs) s += x; return s; }
    static String kinds(Object... xs) { return xs == null ? "null" : xs.length + ""; }
    static class MyException extends Exception {
        final int code;
        MyException(String msg, int code) { super(msg); this.code = code; }
    }
    static void thrower(int n) throws MyException {
        if (n > 2) throw new MyException("too big: " + n, n);
    }
    @SuppressWarnings("finally")
    static int finallyReturn() { try { return 1; } finally { return 2; } }
    static int finallyOrder() {
        int x = 1;
        try { return x; } finally { x = 5; log.append("finally-ran "); }
    }
    static int depth;
    static void recurse() { depth++; recurse(); }
    static class Pair<A, B> {
        final A a; final B b;
        Pair(A a, B b) { this.a = a; this.b = b; }
        <C> Pair<A, C> withB(C c) { return new Pair<>(a, c); }
        @Override public boolean equals(Object o) { return o instanceof Pair<?, ?> p && Objects.equals(a, p.a) && Objects.equals(b, p.b); }
        @Override public int hashCode() { return Objects.hash(a, b); }
        @Override public String toString() { return "(" + a + ", " + b + ")"; }
    }
    static class Resource implements AutoCloseable {
        final String n;
        Resource(String n) { this.n = n; System.out.println("open " + n); }
        public void close() throws Exception { System.out.println("close " + n); throw new IllegalStateException("close failed " + n); }
    }
    enum Color { RED, GREEN, BLUE; Color next() { return values()[(ordinal() + 1) % values().length]; } }

    public static void main(String[] args) throws Exception {
        List<Animal> zoo = new ArrayList<>(List.of(new Dog("rex"), new Cat("tom"), new Puppy("bit"), new Dog("ace", "lab")));
        System.out.println(log);
        Collections.sort(zoo);
        System.out.println(zoo + " " + Animal.created() + " " + maxOf(zoo) + " " + maxOf(List.of(3, 9, 2)));
        for (Animal a : zoo) System.out.print(a.sound() + " " + (a instanceof Dog) + " " + (a instanceof Cat c ? c.name : "-") + "; ");
        System.out.println();
        Stack2<String> st = Stack2.create();
        for (String s : "a b c d".split(" ")) st.push(s);
        StringBuilder sb = new StringBuilder();
        for (String s : st) sb.append(s);
        System.out.println(sb + " " + st.pop() + " " + st.peekOr("z") + " " + st.pop() + st.pop() + st.pop() + " " + st.peekOr("z"));
        try { st.pop(); } catch (NoSuchElementException e) { System.out.println("caught " + e.getMessage()); }
        Objects2 outer = new Objects2();
        counter = 3;
        Objects2.Inner in = outer.new Inner();
        System.out.println(in.get());
        int local = 4;
        class Local { int twice() { return local * 2 + counter; } }
        System.out.println(new Local().twice() + " " + sum() + " " + sum(1, 2, 3) + " " + kinds() + " " + kinds((Object[]) null) + " " + kinds(1, "a", null));
        for (int i = 1; i <= 4; i++) {
            try {
                thrower(i);
                System.out.println("ok " + i);
            } catch (MyException e) {
                System.out.println(e.getMessage() + " code=" + e.code + " " + e);
            }
        }
        System.out.println(finallyReturn() + " " + finallyOrder() + " " + log.toString().contains("finally-ran"));
        try (Resource r1 = new Resource("r1"); Resource r2 = new Resource("r2")) {
            throw new RuntimeException("body");
        } catch (RuntimeException e) {
            System.out.println(e.getMessage() + " suppressed=" + Arrays.toString(e.getSuppressed()));
        }
        try {
            recurse();
        } catch (StackOverflowError e) {
            System.out.println("SOE " + (depth > 500));
        }
        try {
            Object[] objs = new String[1];
            objs[0] = 1;
        } catch (ArrayStoreException e) {
            System.out.println(e);
        }
        try {
            int[] neg = new int[-1];
        } catch (NegativeArraySizeException e) {
            System.out.println(e);
        }
        try {
            throw new Error("custom error");
        } catch (Throwable t) {
            System.out.println(t);
        }
        try {
            try {
                throw new IllegalArgumentException("first");
            } catch (IllegalArgumentException | IllegalStateException e) {
                throw new RuntimeException("wrapped", e);
            }
        } catch (RuntimeException e) {
            System.out.println(e.getMessage() + " <- " + e.getCause().getMessage());
            StackTraceElement[] tr = e.getStackTrace();
            System.out.println(tr[0].getMethodName() + " " + tr[0].getClassName() + " " + (tr[0].getLineNumber() > 0));
        }
        Exception ex = new Exception("trace me");
        java.io.StringWriter sw = new java.io.StringWriter();
        ex.printStackTrace(new java.io.PrintWriter(sw));
        System.out.println(sw.toString().lines().findFirst().get() + " / " + sw.toString().lines().skip(1).findFirst().get().trim());
        Pair<String, Integer> p = new Pair<>("k", 1);
        Pair<String, List<String>> q = p.withB(List.of("x"));
        Set<Pair<String, Integer>> ps = new HashSet<>(List.of(p, new Pair<>("k", 1), new Pair<>("j", 2)));
        System.out.println(p + " " + q + " " + ps.size() + " " + ps.contains(new Pair<>("j", 2)));
        Color c = Color.BLUE;
        switch (c.next()) {
            case RED -> System.out.println("wrapped to red");
            case GREEN, BLUE -> System.out.println("no");
        }
        Map<Color, Integer> cm = new EnumMap<>(Color.class);
        cm.put(Color.GREEN, 1);
        System.out.println(cm + " " + Color.valueOf("GREEN").compareTo(Color.RED) + " " + Arrays.toString(Color.values()));
        try { Color.valueOf("PINK"); } catch (IllegalArgumentException e) { System.out.println(e.getMessage()); }
        // identity, hashing, arrays
        Object o1 = new Object(), o2 = new Object();
        System.out.println(o1.equals(o2) + " " + (o1.hashCode() == o1.hashCode()) + " " + o1.equals(o1) + " " + (System.identityHashCode(o1) == o1.hashCode()));
        String s1 = "hello", s2 = new String("hello"), s3 = "hel" + "lo";
        String lo = "lo";
        String s4 = "hel" + lo;
        System.out.println((s1 == s2) + " " + (s1 == s3) + " " + (s1 == s4) + " " + (s1 == s4.intern()) + " " + s1.equals(s2));
        int[] arr = {1, 2, 3};
        int[] cl = arr.clone();
        cl[0] = 99;
        int[][] jag = {{1}, {2, 3}, {}};
        long[][][] cube = new long[2][3][4];
        cube[1][2][3] = 7;
        char[] chars = {'d', 'a', 'c'};
        Arrays.sort(chars);
        System.out.println(arr[0] + " " + cl[0] + " " + jag[1].length + " " + jag.length + " " + cube[1][2][3] + " " + cube[0].length + " " + new String(chars) + " " + String.valueOf(chars, 1, 2) + " " + arr.getClass().getSimpleName() + " " + jag.getClass().getName());
        // generics, wildcards and functional interfaces
        List<? extends Number> nums = List.of(1, 2.5, 3L);
        double tot = 0;
        for (Number n : nums) tot += n.doubleValue();
        Map<String, Function<Double, Double>> ops = new LinkedHashMap<>();
        ops.put("sq", x -> x * x);
        ops.put("neg", x -> -x);
        ops.put("sqrt", Math::sqrt);
        StringBuilder r = new StringBuilder();
        ops.forEach((k, f) -> r.append(k).append('=').append(f.apply(16.0)).append(' '));
        System.out.println(tot + " " + r);
        BinaryOperator<Integer> gcd = new BinaryOperator<>() {
            public Integer apply(Integer a, Integer b) { return b == 0 ? a : this.apply(b, a % b); }
        };
        System.out.println(gcd.apply(84, 36) + " " + BinaryOperator.minBy(Comparator.<Integer>naturalOrder()).apply(4, 2));
        // garbage: many short-lived objects and a large live set
        List<int[]> keep = new ArrayList<>();
        long check = 0;
        for (int i = 0; i < 200_000; i++) {
            int[] junk = new int[16];
            junk[i % 16] = i;
            check += junk[i % 16];
            String t = "s" + i;
            check += t.length();
            if (i % 1000 == 0) keep.add(new int[1000]);
        }
        Map<Integer, String> big = new HashMap<>();
        for (int i = 0; i < 50_000; i++) big.put(i, Integer.toString(i * 7));
        long bs = 0;
        for (int i = 0; i < 50_000; i += 7) bs += big.get(i).length();
        System.out.println(check + " " + keep.size() + " " + big.size() + " " + bs + " " + big.get(49_999));
        StringBuilder huge = new StringBuilder();
        for (int i = 0; i < 100_000; i++) huge.append((char) ('a' + i % 26));
        System.out.println(huge.length() + " " + huge.charAt(99_999) + " " + huge.toString().hashCode());
        Runtime rt = Runtime.getRuntime();
        System.out.println((rt.totalMemory() > 0) + " " + (rt.maxMemory() >= rt.totalMemory()) + " " + (rt.availableProcessors() > 0));
        long t0 = System.nanoTime(), m0 = System.currentTimeMillis();
        Thread.sleep(20);
        System.out.println((System.nanoTime() - t0 >= 15_000_000) + " " + (m0 > 1_600_000_000_000L) + " " + System.getProperty("line.separator").equals("\n") + " " + System.getProperty("no.such", "dflt") + " " + (System.getenv("PATH") != null) + " " + System.lineSeparator().length());
        Objects.requireNonNull(o1);
        try { Objects.requireNonNull(null, "must not be null"); } catch (NullPointerException e) { System.out.println(e.getMessage()); }
        System.out.println(Objects.toString(null, "nil") + " " + Objects.equals(null, null) + " " + Objects.hashCode(null) + " " + Objects.isNull(null) + " " + Objects.requireNonNullElse(null, "else") + " " + Objects.checkIndex(2, 3));
        System.err.println("to stderr");
        System.exit(counter);
    }
}
