package java.util;

// List.of, Set.of and Map.of: unmodifiable, no nulls. Sets and maps iterate
// in the order the elements were given (the JDK's order is unspecified).
final class ImmutableCollections {
    private ImmutableCollections() {}

    static UnsupportedOperationException uoe() {
        return new UnsupportedOperationException();
    }

    @SafeVarargs
    static <E> List<E> listOf(E... elements) {
        Object[] a = new Object[elements.length];
        for (int i = 0; i < a.length; i++) a[i] = Objects.requireNonNull(elements[i]);
        return new ListN<>(a);
    }

    @SafeVarargs
    static <E> Set<E> setOf(E... elements) {
        LinkedHashMap<E, Boolean> m = new LinkedHashMap<>();
        for (E e : elements)
            if (m.put(Objects.requireNonNull(e), Boolean.TRUE) != null)
                throw new IllegalArgumentException("duplicate element: " + e);
        return new SetN<>(m);
    }

    static <K, V> Map<K, V> mapOf(Object... kv) {
        return mapOfArray(kv);
    }

    @SuppressWarnings("unchecked")
    static <K, V> Map<K, V> mapOfArray(Object[] kv) {
        LinkedHashMap<K, V> m = new LinkedHashMap<>();
        for (int i = 0; i < kv.length; i += 2) {
            K k = (K) Objects.requireNonNull(kv[i]);
            V v = (V) Objects.requireNonNull(kv[i + 1]);
            if (m.put(k, v) != null) throw new IllegalArgumentException("duplicate key: " + k);
        }
        return new MapN<>(m);
    }

    static final class ListN<E> extends AbstractList<E> implements RandomAccess {
        private final Object[] a;

        ListN(Object[] a) {
            this.a = a;
        }

        @SuppressWarnings("unchecked")
        public E get(int index) {
            Objects.checkIndex(index, a.length);
            return (E) a[index];
        }

        public int size() {
            return a.length;
        }

        public boolean contains(Object o) {
            return indexOf(Objects.requireNonNull(o)) >= 0;
        }

        public boolean add(E e) { throw uoe(); }
        public void add(int i, E e) { throw uoe(); }
        public E set(int i, E e) { throw uoe(); }
        public E remove(int i) { throw uoe(); }
        public boolean remove(Object o) { throw uoe(); }
        public boolean addAll(Collection<? extends E> c) { throw uoe(); }
        public boolean removeAll(Collection<?> c) { throw uoe(); }
        public boolean retainAll(Collection<?> c) { throw uoe(); }
        public boolean removeIf(java.util.function.Predicate<? super E> p) { throw uoe(); }
        public void replaceAll(java.util.function.UnaryOperator<E> op) { throw uoe(); }
        public void sort(Comparator<? super E> c) { throw uoe(); }
        public void clear() { throw uoe(); }
    }

    static final class SetN<E> extends AbstractSet<E> {
        private final LinkedHashMap<E, Boolean> m;

        SetN(LinkedHashMap<E, Boolean> m) {
            this.m = m;
        }

        public Iterator<E> iterator() {
            Iterator<E> it = m.keySet().iterator();
            return new Iterator<E>() {
                public boolean hasNext() {
                    return it.hasNext();
                }

                public E next() {
                    return it.next();
                }
            };
        }

        public int size() {
            return m.size();
        }

        public boolean contains(Object o) {
            return m.containsKey(Objects.requireNonNull(o));
        }

        public boolean add(E e) { throw uoe(); }
        public boolean remove(Object o) { throw uoe(); }
        public boolean addAll(Collection<? extends E> c) { throw uoe(); }
        public boolean removeAll(Collection<?> c) { throw uoe(); }
        public boolean retainAll(Collection<?> c) { throw uoe(); }
        public boolean removeIf(java.util.function.Predicate<? super E> p) { throw uoe(); }
        public void clear() { throw uoe(); }
    }

    static final class MapN<K, V> extends AbstractMap<K, V> {
        private final LinkedHashMap<K, V> m;

        MapN(LinkedHashMap<K, V> m) {
            this.m = m;
        }

        public Set<Map.Entry<K, V>> entrySet() {
            return Collections.unmodifiableMap(m).entrySet();
        }

        public V get(Object key) {
            return m.get(Objects.requireNonNull(key));
        }

        public boolean containsKey(Object key) {
            return m.containsKey(Objects.requireNonNull(key));
        }

        public boolean containsValue(Object value) {
            return m.containsValue(Objects.requireNonNull(value));
        }

        public int size() {
            return m.size();
        }

        public V put(K k, V v) { throw uoe(); }
        public V remove(Object k) { throw uoe(); }
        public void putAll(Map<? extends K, ? extends V> map) { throw uoe(); }
        public void clear() { throw uoe(); }
        public V putIfAbsent(K k, V v) { throw uoe(); }
        public V merge(K k, V v, java.util.function.BiFunction<? super V, ? super V, ? extends V> f) { throw uoe(); }
        public V compute(K k, java.util.function.BiFunction<? super K, ? super V, ? extends V> f) { throw uoe(); }
        public V computeIfAbsent(K k, java.util.function.Function<? super K, ? extends V> f) { throw uoe(); }
        public V computeIfPresent(K k, java.util.function.BiFunction<? super K, ? super V, ? extends V> f) { throw uoe(); }
        public void replaceAll(java.util.function.BiFunction<? super K, ? super V, ? extends V> f) { throw uoe(); }
    }
}
