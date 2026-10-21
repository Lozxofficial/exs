import java.util.*;
import java.util.function.*;
import java.util.stream.*;

// Collections, iteration order, lambdas, method references and streams.
public class Collect {
    record Person(String name, int age, String city) {}

    public static void main(String[] args) {
        Map<String, Integer> hm = new HashMap<>();
        String[] words = "the quick brown fox jumps over the lazy dog and the cat sat on the mat with a hat".split(" ");
        for (String w : words) hm.merge(w, 1, Integer::sum);
        System.out.println(hm);
        System.out.println(hm.keySet() + " " + hm.values());
        Set<Integer> hs = new HashSet<>();
        for (int i = 0; i < 40; i += 3) hs.add(i * 37 % 101);
        System.out.println(hs);
        Map<String, Integer> tm = new TreeMap<>(hm);
        System.out.println(tm + " " + ((TreeMap<String, Integer>) tm).headMap("fox") + " " + ((TreeMap<String, Integer>) tm).ceilingKey("p"));
        TreeMap<Integer, String> nav = new TreeMap<>();
        for (int i = 0; i < 10; i++) nav.put(i * 10, "v" + i);
        System.out.println(nav.descendingMap() + " " + nav.subMap(20, true, 50, false) + " " + nav.floorEntry(55) + " " + nav.pollFirstEntry() + " " + nav.lastKey());
        LinkedHashMap<String, Integer> lru = new LinkedHashMap<>(16, 0.75f, true) {
            protected boolean removeEldestEntry(Map.Entry<String, Integer> e) { return size() > 3; }
        };
        for (String k : List.of("a", "b", "c", "a", "d", "b", "e")) lru.put(k, k.charAt(0) - 'a');
        System.out.println(lru);
        List<Integer> al = new ArrayList<>(List.of(5, 2, 8, 1, 9, 3));
        al.sort(null);
        al.removeIf(i -> i % 2 == 0);
        al.replaceAll(i -> i * 10);
        System.out.println(al + " " + al.indexOf(50) + " " + al.contains(90) + " " + al.subList(1, 3) + " " + Collections.max(al) + " " + al.reversed());
        LinkedList<String> ll = new LinkedList<>();
        ll.add("m"); ll.addFirst("f"); ll.addLast("l"); ll.push("p");
        System.out.println(ll + " " + ll.pop() + " " + ll.peekLast() + " " + ll);
        Deque<Integer> dq = new ArrayDeque<>();
        for (int i = 0; i < 20; i++) { if (i % 3 == 0) dq.offerFirst(i); else dq.offerLast(i); }
        System.out.println(dq + " " + dq.pollFirst() + " " + dq.pollLast());
        PriorityQueue<int[]> pq = new PriorityQueue<>((a, b) -> a[0] != b[0] ? Integer.compare(a[0], b[0]) : b[1] - a[1]);
        int[][] items = {{5, 1}, {3, 2}, {5, 3}, {1, 4}, {3, 5}, {9, 6}};
        for (int[] it : items) pq.add(it);
        StringBuilder sb = new StringBuilder();
        while (!pq.isEmpty()) { int[] t = pq.poll(); sb.append(t[0]).append(':').append(t[1]).append(' '); }
        System.out.println(sb);
        PriorityQueue<Integer> pqi = new PriorityQueue<>(List.of(9, 4, 7, 1, 8, 2));
        System.out.println(pqi);
        List<Person> people = List.of(new Person("Ann", 31, "Oslo"), new Person("Bob", 25, "Rome"), new Person("Cid", 31, "Oslo"),
                                      new Person("Dee", 42, "Lima"), new Person("Eve", 25, "Rome"), new Person("Fay", 19, "Oslo"));
        System.out.println(people.stream().sorted(Comparator.comparingInt(Person::age).thenComparing(Person::name, Comparator.reverseOrder())).map(Person::name).toList());
        System.out.println(people.stream().collect(Collectors.groupingBy(Person::city, Collectors.counting())));
        Map<String, String> byCity = people.stream().collect(Collectors.groupingBy(Person::city, TreeMap::new, Collectors.mapping(Person::name, Collectors.joining("+", "[", "]"))));
        System.out.println(byCity);
        System.out.println(people.stream().collect(Collectors.partitioningBy(p -> p.age() > 30)));
        System.out.println(people.stream().collect(Collectors.averagingInt(Person::age)) + " " + people.stream().mapToInt(Person::age).summaryStatistics());
        System.out.println(people.stream().collect(Collectors.toMap(Person::name, Person::age)) + " " + people.stream().map(Person::city).distinct().count());
        System.out.println(people.stream().max(Comparator.comparing(Person::age)).get() + " " + people.stream().anyMatch(p -> p.name().startsWith("E")) + " " + people.stream().allMatch(p -> p.age() > 20));
        System.out.println(IntStream.rangeClosed(1, 10).filter(i -> i % 2 == 1).boxed().collect(Collectors.toList()) + " " + IntStream.range(0, 5).map(i -> i * i).sum());
        System.out.println(Stream.iterate(1, i -> i * 2).limit(10).reduce(0, Integer::sum) + " " + Stream.iterate(1, i -> i < 100, i -> i * 3).toList());
        System.out.println(Stream.of("a", "bb", "ccc").flatMap(s -> s.chars().mapToObj(c -> (char) c)).map(String::valueOf).collect(Collectors.joining(",")));
        System.out.println(Stream.generate(() -> "z").limit(3).toList() + " " + Stream.of(3, 1, 2).sorted().findFirst().orElse(-1) + " " + Stream.empty().findAny().isPresent());
        System.out.println(DoubleStream.of(1.5, 2.5, 3.5).average().getAsDouble() + " " + LongStream.rangeClosed(1, 20).reduce(1, (a, b) -> a * b) + " " + IntStream.of(3, 1, 2).sorted().boxed().toList());
        System.out.println(Stream.of("x", "y", "z").skip(1).peek(s -> System.out.print("peek " + s + "; ")).toList());
        System.out.println(Arrays.asList(1, 2, 3).stream().mapToDouble(i -> i / 2.0).boxed().toList() + " " + Stream.of(1, 2, 3, 4, 5, 6).takeWhile(i -> i < 4).toList() + " " + Stream.of(1, 2, 3, 4, 1).dropWhile(i -> i < 3).toList());
        System.out.println(Stream.of("apple", "avocado", "banana", "blueberry", "cherry").collect(Collectors.groupingBy(s -> s.charAt(0), Collectors.summingInt(String::length))));
        System.out.println(IntStream.range(0, 20).boxed().collect(Collectors.toSet()) + " " + Stream.of(1, 2, 3).mapMulti((Integer i, Consumer<Object> sink) -> { sink.accept(i); sink.accept(-i); }).toList());
        Function<Integer, Integer> dbl = i -> i * 2, inc = i -> i + 1;
        BiFunction<Integer, Integer, Integer> add = Integer::sum;
        Supplier<List<String>> sup = ArrayList::new;
        UnaryOperator<String> up = String::toUpperCase;
        Predicate<String> empty = String::isEmpty;
        System.out.println(dbl.andThen(inc).apply(5) + " " + dbl.compose(inc).apply(5) + " " + add.apply(2, 3) + " " + sup.get() + " " + up.apply("hi") + " " + empty.negate().test("") + " " + Function.identity().apply("id"));
        int base = 10;
        IntBinaryOperator op = (a, b) -> a * base + b;
        Runnable r = () -> System.out.println("run " + op.applyAsInt(4, 2));
        r.run();
        Optional<String> opt = Optional.of("val");
        System.out.println(opt.map(String::length).orElse(0) + " " + Optional.empty().or(() -> Optional.of("alt")).get() + " " + opt.filter(s -> s.length() > 5).isEmpty() + " " + opt + " " + Optional.ofNullable(null));
        Map<String, List<Integer>> multi = new TreeMap<>();
        for (int i = 0; i < 10; i++) multi.computeIfAbsent(i % 3 == 0 ? "three" : "other", k -> new ArrayList<>()).add(i);
        multi.computeIfPresent("other", (k, v) -> v.subList(0, 2));
        System.out.println(multi + " " + multi.getOrDefault("none", List.of()) + " " + multi.entrySet().iterator().next().getKey());
        Iterator<Integer> it = al.iterator();
        try {
            while (it.hasNext()) if (it.next() == 30) al.add(1);
        } catch (ConcurrentModificationException e) {
            System.out.println("CME");
        }
        try {
            List.of(1).add(2);
        } catch (UnsupportedOperationException e) {
            System.out.println("UOE " + e.getMessage());
        }
        List<Integer> shuffled = new ArrayList<>(IntStream.range(0, 10).boxed().toList());
        Collections.shuffle(shuffled, new Random(42));
        System.out.println(shuffled + " " + new Random(7).nextInt(100) + " " + new Random(7).nextDouble() + " " + new Random(1).nextLong() + " " + new Random(3).nextGaussian());
        Collections.reverse(shuffled);
        Collections.swap(shuffled, 0, 9);
        System.out.println(shuffled + " " + Collections.frequency(List.of(1, 2, 1, 1), 1) + " " + Collections.nCopies(3, "ab") + " " + Collections.unmodifiableList(shuffled).size());
        EnumMap<Thread.State, Integer> em = new EnumMap<>(Thread.State.class);
        em.put(Thread.State.WAITING, 1); em.put(Thread.State.NEW, 2);
        System.out.println(em + " " + EnumSet.range(Thread.State.RUNNABLE, Thread.State.TIMED_WAITING) + " " + EnumSet.complementOf(EnumSet.of(Thread.State.NEW)));
        String[] sa = {"pear", "Apple", "fig", "banana"};
        Arrays.sort(sa, String.CASE_INSENSITIVE_ORDER);
        System.out.println(String.join(",", sa) + " " + Arrays.asList(sa).indexOf("fig") + " " + Arrays.equals(new int[]{1}, new int[]{1}) + " " + Arrays.hashCode(new int[]{1, 2}));
        Integer[] boxed = {3, 1, 2};
        Arrays.sort(boxed, Collections.reverseOrder());
        int[] filled = new int[5];
        Arrays.fill(filled, 7);
        System.out.println(Arrays.toString(boxed) + " " + Arrays.toString(filled) + " " + Arrays.toString(Arrays.copyOfRange(new int[]{1, 2, 3, 4}, 1, 6)));
        Map<Character, Integer> counts = new TreeMap<>(Comparator.reverseOrder());
        for (char ch : "hello world".toCharArray()) if (ch != ' ') counts.put(ch, counts.getOrDefault(ch, 0) + 1);
        System.out.println(counts + " " + Map.of("k", 1) + " " + Map.entry("e", 2) + " " + new AbstractMap.SimpleEntry<>("s", 3));
        StringJoiner sj = new StringJoiner(", ", "{", "}");
        sj.setEmptyValue("EMPTY");
        System.out.println(sj + " " + sj.add("one").add("two"));
        Hashtable<String, Integer> ht = new Hashtable<>();
        for (String w : List.of("alpha", "beta", "gamma", "delta")) ht.put(w, w.length());
        Vector<Integer> v = new Vector<>(List.of(1, 2, 3));
        Stack<String> st = new Stack<>();
        st.push("a"); st.push("b");
        System.out.println(ht + " " + v + " " + st.peek() + " " + st);
        BitSet bs = new BitSet();
        bs.set(1); bs.set(5); bs.set(64);
        System.out.println(bs + " " + bs.cardinality() + " " + bs.nextSetBit(2));
    }
}
