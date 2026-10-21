package java.util;

import java.util.function.BiConsumer;
import java.util.function.BiFunction;
import java.util.function.Function;

// A red-black tree (Cormen, Leiserson and Rivest), as in the JDK.
public class TreeMap<K, V> extends AbstractMap<K, V> implements NavigableMap<K, V>, Cloneable, java.io.Serializable {
    private final Comparator<? super K> comparator;
    private transient TEntry<K, V> root;
    private transient int size = 0;
    private transient int modCount = 0;

    public TreeMap() {
        comparator = null;
    }

    public TreeMap(Comparator<? super K> comparator) {
        this.comparator = comparator;
    }

    public TreeMap(Map<? extends K, ? extends V> m) {
        comparator = m instanceof SortedMap<?, ?> sm ? castComparator(sm.comparator()) : null;
        putAll(m);
    }

    public TreeMap(SortedMap<K, ? extends V> m) {
        comparator = m.comparator();
        putAll(m);
    }

    @SuppressWarnings("unchecked")
    private static <K> Comparator<? super K> castComparator(Comparator<?> c) {
        return (Comparator<? super K>) c;
    }

    public int size() {
        return size;
    }

    public boolean containsKey(Object key) {
        return getEntry(key) != null;
    }

    public boolean containsValue(Object value) {
        for (TEntry<K, V> e = getFirstEntry(); e != null; e = successor(e))
            if (Objects.equals(value, e.value)) return true;
        return false;
    }

    public V get(Object key) {
        TEntry<K, V> p = getEntry(key);
        return p == null ? null : p.value;
    }

    public Comparator<? super K> comparator() {
        return comparator;
    }

    public K firstKey() {
        return key(getFirstEntry());
    }

    public K lastKey() {
        return key(getLastEntry());
    }

    @SuppressWarnings("unchecked")
    final int compare(Object k1, Object k2) {
        return comparator == null ? ((Comparable<? super K>) k1).compareTo((K) k2) : comparator.compare((K) k1, (K) k2);
    }

    final TEntry<K, V> getEntry(Object key) {
        if (comparator == null) Objects.requireNonNull(key);
        TEntry<K, V> p = root;
        while (p != null) {
            int cmp = compare(key, p.key);
            if (cmp < 0) p = p.left;
            else if (cmp > 0) p = p.right;
            else return p;
        }
        return null;
    }

    final TEntry<K, V> getCeilingEntry(Object key) {
        TEntry<K, V> p = root;
        while (p != null) {
            int cmp = compare(key, p.key);
            if (cmp < 0) {
                if (p.left != null) p = p.left;
                else return p;
            } else if (cmp > 0) {
                if (p.right != null) {
                    p = p.right;
                } else {
                    TEntry<K, V> parent = p.parent;
                    TEntry<K, V> ch = p;
                    while (parent != null && ch == parent.right) {
                        ch = parent;
                        parent = parent.parent;
                    }
                    return parent;
                }
            } else {
                return p;
            }
        }
        return null;
    }

    final TEntry<K, V> getFloorEntry(Object key) {
        TEntry<K, V> p = root;
        while (p != null) {
            int cmp = compare(key, p.key);
            if (cmp > 0) {
                if (p.right != null) p = p.right;
                else return p;
            } else if (cmp < 0) {
                if (p.left != null) {
                    p = p.left;
                } else {
                    TEntry<K, V> parent = p.parent;
                    TEntry<K, V> ch = p;
                    while (parent != null && ch == parent.left) {
                        ch = parent;
                        parent = parent.parent;
                    }
                    return parent;
                }
            } else {
                return p;
            }
        }
        return null;
    }

    final TEntry<K, V> getHigherEntry(Object key) {
        TEntry<K, V> p = root;
        while (p != null) {
            int cmp = compare(key, p.key);
            if (cmp < 0) {
                if (p.left != null) p = p.left;
                else return p;
            } else {
                if (p.right != null) {
                    p = p.right;
                } else {
                    TEntry<K, V> parent = p.parent;
                    TEntry<K, V> ch = p;
                    while (parent != null && ch == parent.right) {
                        ch = parent;
                        parent = parent.parent;
                    }
                    return parent;
                }
            }
        }
        return null;
    }

    final TEntry<K, V> getLowerEntry(Object key) {
        TEntry<K, V> p = root;
        while (p != null) {
            int cmp = compare(key, p.key);
            if (cmp > 0) {
                if (p.right != null) p = p.right;
                else return p;
            } else {
                if (p.left != null) {
                    p = p.left;
                } else {
                    TEntry<K, V> parent = p.parent;
                    TEntry<K, V> ch = p;
                    while (parent != null && ch == parent.left) {
                        ch = parent;
                        parent = parent.parent;
                    }
                    return parent;
                }
            }
        }
        return null;
    }

    public V put(K key, V value) {
        return put(key, value, true);
    }

    public V putIfAbsent(K key, V value) {
        return put(key, value, false);
    }

    private V put(K key, V value, boolean replaceOld) {
        TEntry<K, V> t = root;
        if (t == null) {
            compare(key, key); // type (and null) check
            root = new TEntry<>(key, value, null);
            size = 1;
            modCount++;
            return null;
        }
        if (comparator == null) Objects.requireNonNull(key);
        int cmp;
        TEntry<K, V> parent;
        do {
            parent = t;
            cmp = compare(key, t.key);
            if (cmp < 0) {
                t = t.left;
            } else if (cmp > 0) {
                t = t.right;
            } else {
                V oldValue = t.value;
                if (replaceOld || oldValue == null) t.value = value;
                return oldValue;
            }
        } while (t != null);
        addEntry(key, value, parent, cmp < 0);
        return null;
    }

    private void addEntry(K key, V value, TEntry<K, V> parent, boolean addToLeft) {
        TEntry<K, V> e = new TEntry<>(key, value, parent);
        if (addToLeft) parent.left = e;
        else parent.right = e;
        fixAfterInsertion(e);
        size++;
        modCount++;
    }

    public V computeIfAbsent(K key, Function<? super K, ? extends V> mappingFunction) {
        Objects.requireNonNull(mappingFunction);
        TEntry<K, V> e = getEntry(key);
        if (e != null && e.value != null) return e.value;
        int mc = modCount;
        V v = mappingFunction.apply(key);
        if (mc != modCount) throw new ConcurrentModificationException();
        if (v == null) return null;
        if (e != null) e.value = v;
        else put(key, v);
        return v;
    }

    public V computeIfPresent(K key, BiFunction<? super K, ? super V, ? extends V> remappingFunction) {
        Objects.requireNonNull(remappingFunction);
        TEntry<K, V> e = getEntry(key);
        if (e == null || e.value == null) return null;
        int mc = modCount;
        V v = remappingFunction.apply(key, e.value);
        if (mc != modCount) throw new ConcurrentModificationException();
        if (v == null) deleteEntry(e);
        else e.value = v;
        return v;
    }

    public V compute(K key, BiFunction<? super K, ? super V, ? extends V> remappingFunction) {
        Objects.requireNonNull(remappingFunction);
        TEntry<K, V> e = getEntry(key);
        int mc = modCount;
        V v = remappingFunction.apply(key, e == null ? null : e.value);
        if (mc != modCount) throw new ConcurrentModificationException();
        if (e != null) {
            if (v == null) deleteEntry(e);
            else e.value = v;
        } else if (v != null) {
            put(key, v);
        }
        return v;
    }

    public V merge(K key, V value, BiFunction<? super V, ? super V, ? extends V> remappingFunction) {
        Objects.requireNonNull(remappingFunction);
        Objects.requireNonNull(value);
        TEntry<K, V> e = getEntry(key);
        if (e == null) {
            put(key, value);
            return value;
        }
        V v = e.value == null ? value : remappingFunction.apply(e.value, value);
        if (v == null) deleteEntry(e);
        else e.value = v;
        return v;
    }

    public V remove(Object key) {
        TEntry<K, V> p = getEntry(key);
        if (p == null) return null;
        V oldValue = p.value;
        deleteEntry(p);
        return oldValue;
    }

    public void clear() {
        modCount++;
        size = 0;
        root = null;
    }

    @SuppressWarnings("unchecked")
    public Object clone() {
        TreeMap<K, V> clone;
        try {
            clone = (TreeMap<K, V>) super.clone();
        } catch (CloneNotSupportedException e) {
            throw new InternalError(e);
        }
        clone.root = null;
        clone.size = 0;
        clone.modCount = 0;
        clone.entrySet = null;
        clone.navigableKeySet = null;
        clone.descendingMap = null;
        for (TEntry<K, V> e = getFirstEntry(); e != null; e = successor(e)) clone.put(e.key, e.value);
        return clone;
    }

    public Map.Entry<K, V> firstEntry() {
        return exportEntry(getFirstEntry());
    }

    public Map.Entry<K, V> lastEntry() {
        return exportEntry(getLastEntry());
    }

    public Map.Entry<K, V> pollFirstEntry() {
        TEntry<K, V> p = getFirstEntry();
        Map.Entry<K, V> result = exportEntry(p);
        if (p != null) deleteEntry(p);
        return result;
    }

    public Map.Entry<K, V> pollLastEntry() {
        TEntry<K, V> p = getLastEntry();
        Map.Entry<K, V> result = exportEntry(p);
        if (p != null) deleteEntry(p);
        return result;
    }

    public Map.Entry<K, V> lowerEntry(K key) {
        return exportEntry(getLowerEntry(key));
    }

    public K lowerKey(K key) {
        return keyOrNull(getLowerEntry(key));
    }

    public Map.Entry<K, V> floorEntry(K key) {
        return exportEntry(getFloorEntry(key));
    }

    public K floorKey(K key) {
        return keyOrNull(getFloorEntry(key));
    }

    public Map.Entry<K, V> ceilingEntry(K key) {
        return exportEntry(getCeilingEntry(key));
    }

    public K ceilingKey(K key) {
        return keyOrNull(getCeilingEntry(key));
    }

    public Map.Entry<K, V> higherEntry(K key) {
        return exportEntry(getHigherEntry(key));
    }

    public K higherKey(K key) {
        return keyOrNull(getHigherEntry(key));
    }

    public V putFirst(K k, V v) {
        throw new UnsupportedOperationException();
    }

    public V putLast(K k, V v) {
        throw new UnsupportedOperationException();
    }

    private transient Set<Map.Entry<K, V>> entrySet;
    private transient KeySet<K> navigableKeySet;
    private transient NavigableMap<K, V> descendingMap;

    public Set<K> keySet() {
        return navigableKeySet();
    }

    public NavigableSet<K> navigableKeySet() {
        KeySet<K> nks = navigableKeySet;
        return (nks != null) ? nks : (navigableKeySet = new KeySet<>(this));
    }

    public NavigableSet<K> descendingKeySet() {
        return descendingMap().navigableKeySet();
    }

    public Collection<V> values() {
        Collection<V> vs = values;
        if (vs == null) {
            vs = new AbstractCollection<V>() {
                public Iterator<V> iterator() {
                    return new EntryIterator<>(TreeMap.this, getFirstEntry(), null, false, ValueOf.INSTANCE);
                }

                public int size() {
                    return TreeMap.this.size();
                }

                public boolean contains(Object o) {
                    return TreeMap.this.containsValue(o);
                }

                public void clear() {
                    TreeMap.this.clear();
                }
            };
            values = vs;
        }
        return vs;
    }

    public Set<Map.Entry<K, V>> entrySet() {
        Set<Map.Entry<K, V>> es = entrySet;
        return (es != null) ? es : (entrySet = new EntrySet<>(new SubMap<>(this, true, null, true, true, null, true, false)));
    }

    public NavigableMap<K, V> descendingMap() {
        NavigableMap<K, V> km = descendingMap;
        return (km != null) ? km : (descendingMap = new SubMap<>(this, true, null, true, true, null, true, true));
    }

    public NavigableMap<K, V> subMap(K fromKey, boolean fromInclusive, K toKey, boolean toInclusive) {
        return new SubMap<>(this, false, fromKey, fromInclusive, false, toKey, toInclusive, false);
    }

    public NavigableMap<K, V> headMap(K toKey, boolean inclusive) {
        return new SubMap<>(this, true, null, true, false, toKey, inclusive, false);
    }

    public NavigableMap<K, V> tailMap(K fromKey, boolean inclusive) {
        return new SubMap<>(this, false, fromKey, inclusive, true, null, true, false);
    }

    public SortedMap<K, V> subMap(K fromKey, K toKey) {
        return subMap(fromKey, true, toKey, false);
    }

    public SortedMap<K, V> headMap(K toKey) {
        return headMap(toKey, false);
    }

    public SortedMap<K, V> tailMap(K fromKey) {
        return tailMap(fromKey, true);
    }

    public boolean replace(K key, V oldValue, V newValue) {
        TEntry<K, V> p = getEntry(key);
        if (p != null && Objects.equals(oldValue, p.value)) {
            p.value = newValue;
            return true;
        }
        return false;
    }

    public V replace(K key, V value) {
        TEntry<K, V> p = getEntry(key);
        if (p != null) {
            V oldValue = p.value;
            p.value = value;
            return oldValue;
        }
        return null;
    }

    public void forEach(BiConsumer<? super K, ? super V> action) {
        Objects.requireNonNull(action);
        int expectedModCount = modCount;
        for (TEntry<K, V> e = getFirstEntry(); e != null; e = successor(e)) {
            action.accept(e.key, e.value);
            if (expectedModCount != modCount) throw new ConcurrentModificationException();
        }
    }

    public void replaceAll(BiFunction<? super K, ? super V, ? extends V> function) {
        Objects.requireNonNull(function);
        int expectedModCount = modCount;
        for (TEntry<K, V> e = getFirstEntry(); e != null; e = successor(e)) {
            e.value = function.apply(e.key, e.value);
            if (expectedModCount != modCount) throw new ConcurrentModificationException();
        }
    }

    // --- views ---

    // what an iterator returns for each entry
    interface Extract {
        Object get(TEntry<?, ?> e);
    }

    enum KeyOf implements Extract {
        INSTANCE;

        public Object get(TEntry<?, ?> e) {
            return e.key;
        }
    }

    enum ValueOf implements Extract {
        INSTANCE;

        public Object get(TEntry<?, ?> e) {
            return e.value;
        }
    }

    enum Itself implements Extract {
        INSTANCE;

        public Object get(TEntry<?, ?> e) {
            return e;
        }
    }

    // from first, in order (or reverse order), stopping before fence
    static final class EntryIterator<K, V, T> implements Iterator<T> {
        final TreeMap<K, V> m;
        TEntry<K, V> next, lastReturned;
        final Object fenceKey;
        final boolean hasFence, descending;
        final Extract extract;
        int expectedModCount;

        EntryIterator(TreeMap<K, V> m, TEntry<K, V> first, TEntry<K, V> fence, boolean descending, Extract extract) {
            this.m = m;
            this.next = first;
            this.hasFence = fence != null;
            this.fenceKey = fence == null ? null : fence.key;
            this.descending = descending;
            this.extract = extract;
            this.expectedModCount = m.modCount;
            if (next != null && hasFence && m.compare(next.key, fenceKey) == 0) next = null;
        }

        public boolean hasNext() {
            return next != null;
        }

        @SuppressWarnings("unchecked")
        public T next() {
            TEntry<K, V> e = next;
            if (e == null) throw new NoSuchElementException();
            if (m.modCount != expectedModCount) throw new ConcurrentModificationException();
            next = descending ? predecessor(e) : successor(e);
            if (next != null && hasFence && m.compare(next.key, fenceKey) == 0) next = null;
            lastReturned = e;
            return (T) extract.get(e);
        }

        public void remove() {
            if (lastReturned == null) throw new IllegalStateException();
            if (m.modCount != expectedModCount) throw new ConcurrentModificationException();
            // deleting an entry with two children copies its successor into it
            if (!descending && lastReturned.left != null && lastReturned.right != null) next = lastReturned;
            m.deleteEntry(lastReturned);
            expectedModCount = m.modCount;
            lastReturned = null;
        }
    }

    // A range of the map, ascending or descending. The whole map is a range
    // with no bounds.
    static final class SubMap<K, V> extends AbstractMap<K, V> implements NavigableMap<K, V>, java.io.Serializable {
        final TreeMap<K, V> m;
        final K lo, hi;
        final boolean fromStart, toEnd;
        final boolean loInclusive, hiInclusive;
        final boolean descending;

        SubMap(TreeMap<K, V> m, boolean fromStart, K lo, boolean loInclusive, boolean toEnd, K hi, boolean hiInclusive,
                boolean descending) {
            if (!fromStart && !toEnd) {
                if (m.compare(lo, hi) > 0) throw new IllegalArgumentException("fromKey > toKey");
            } else {
                if (!fromStart) m.compare(lo, lo);
                if (!toEnd) m.compare(hi, hi);
            }
            this.m = m;
            this.fromStart = fromStart;
            this.lo = lo;
            this.loInclusive = loInclusive;
            this.toEnd = toEnd;
            this.hi = hi;
            this.hiInclusive = hiInclusive;
            this.descending = descending;
        }

        final boolean tooLow(Object key) {
            if (!fromStart) {
                int c = m.compare(key, lo);
                if (c < 0 || (c == 0 && !loInclusive)) return true;
            }
            return false;
        }

        final boolean tooHigh(Object key) {
            if (!toEnd) {
                int c = m.compare(key, hi);
                if (c > 0 || (c == 0 && !hiInclusive)) return true;
            }
            return false;
        }

        final boolean inRange(Object key) {
            return !tooLow(key) && !tooHigh(key);
        }

        final boolean inClosedRange(Object key) {
            return (fromStart || m.compare(key, lo) >= 0) && (toEnd || m.compare(hi, key) >= 0);
        }

        final boolean inRange(Object key, boolean inclusive) {
            return inclusive ? inRange(key) : inClosedRange(key);
        }

        // in the map's own (ascending) order
        final TEntry<K, V> absLowest() {
            TEntry<K, V> e = fromStart ? m.getFirstEntry() : (loInclusive ? m.getCeilingEntry(lo) : m.getHigherEntry(lo));
            return (e == null || tooHigh(e.key)) ? null : e;
        }

        final TEntry<K, V> absHighest() {
            TEntry<K, V> e = toEnd ? m.getLastEntry() : (hiInclusive ? m.getFloorEntry(hi) : m.getLowerEntry(hi));
            return (e == null || tooLow(e.key)) ? null : e;
        }

        final TEntry<K, V> absCeiling(K key) {
            if (tooLow(key)) return absLowest();
            TEntry<K, V> e = m.getCeilingEntry(key);
            return (e == null || tooHigh(e.key)) ? null : e;
        }

        final TEntry<K, V> absHigher(K key) {
            if (tooLow(key)) return absLowest();
            TEntry<K, V> e = m.getHigherEntry(key);
            return (e == null || tooHigh(e.key)) ? null : e;
        }

        final TEntry<K, V> absFloor(K key) {
            if (tooHigh(key)) return absHighest();
            TEntry<K, V> e = m.getFloorEntry(key);
            return (e == null || tooLow(e.key)) ? null : e;
        }

        final TEntry<K, V> absLower(K key) {
            if (tooHigh(key)) return absHighest();
            TEntry<K, V> e = m.getLowerEntry(key);
            return (e == null || tooLow(e.key)) ? null : e;
        }

        // the entry past the end, in each direction
        final TEntry<K, V> absHighFence() {
            return toEnd ? null : (hiInclusive ? m.getHigherEntry(hi) : m.getCeilingEntry(hi));
        }

        final TEntry<K, V> absLowFence() {
            return fromStart ? null : (loInclusive ? m.getLowerEntry(lo) : m.getFloorEntry(lo));
        }

        // in this view's order
        TEntry<K, V> lowest() {
            return descending ? absHighest() : absLowest();
        }

        TEntry<K, V> highest() {
            return descending ? absLowest() : absHighest();
        }

        TEntry<K, V> ceiling(K key) {
            return descending ? absFloor(key) : absCeiling(key);
        }

        TEntry<K, V> higher(K key) {
            return descending ? absLower(key) : absHigher(key);
        }

        TEntry<K, V> floor(K key) {
            return descending ? absCeiling(key) : absFloor(key);
        }

        TEntry<K, V> lower(K key) {
            return descending ? absHigher(key) : absLower(key);
        }

        <T> Iterator<T> iterator(Extract x) {
            return descending ? new EntryIterator<>(m, absHighest(), absLowFence(), true, x)
                    : new EntryIterator<>(m, absLowest(), absHighFence(), false, x);
        }

        <T> Iterator<T> descendingIterator(Extract x) {
            return descending ? new EntryIterator<>(m, absLowest(), absHighFence(), false, x)
                    : new EntryIterator<>(m, absHighest(), absLowFence(), true, x);
        }

        boolean whole() {
            return fromStart && toEnd;
        }

        public boolean isEmpty() {
            return whole() ? m.isEmpty() : absLowest() == null;
        }

        public int size() {
            if (whole()) return m.size();
            int n = 0;
            for (Iterator<?> it = iterator(Itself.INSTANCE); it.hasNext(); it.next()) n++;
            return n;
        }

        public final boolean containsKey(Object key) {
            return inRange(key) && m.containsKey(key);
        }

        public final V put(K key, V value) {
            if (!inRange(key)) throw new IllegalArgumentException("key out of range");
            return m.put(key, value);
        }

        public final V get(Object key) {
            return !inRange(key) ? null : m.get(key);
        }

        public final V remove(Object key) {
            return !inRange(key) ? null : m.remove(key);
        }

        public void clear() {
            if (whole()) m.clear();
            else super.clear();
        }

        public Comparator<? super K> comparator() {
            return descending ? Collections.reverseOrder(m.comparator()) : m.comparator();
        }

        public final Map.Entry<K, V> ceilingEntry(K key) {
            return exportEntry(ceiling(key));
        }

        public final K ceilingKey(K key) {
            return keyOrNull(ceiling(key));
        }

        public final Map.Entry<K, V> higherEntry(K key) {
            return exportEntry(higher(key));
        }

        public final K higherKey(K key) {
            return keyOrNull(higher(key));
        }

        public final Map.Entry<K, V> floorEntry(K key) {
            return exportEntry(floor(key));
        }

        public final K floorKey(K key) {
            return keyOrNull(floor(key));
        }

        public final Map.Entry<K, V> lowerEntry(K key) {
            return exportEntry(lower(key));
        }

        public final K lowerKey(K key) {
            return keyOrNull(lower(key));
        }

        public final K firstKey() {
            return key(lowest());
        }

        public final K lastKey() {
            return key(highest());
        }

        public final Map.Entry<K, V> firstEntry() {
            return exportEntry(lowest());
        }

        public final Map.Entry<K, V> lastEntry() {
            return exportEntry(highest());
        }

        public final Map.Entry<K, V> pollFirstEntry() {
            TEntry<K, V> e = lowest();
            Map.Entry<K, V> result = exportEntry(e);
            if (e != null) m.deleteEntry(e);
            return result;
        }

        public final Map.Entry<K, V> pollLastEntry() {
            TEntry<K, V> e = highest();
            Map.Entry<K, V> result = exportEntry(e);
            if (e != null) m.deleteEntry(e);
            return result;
        }

        public final NavigableSet<K> navigableKeySet() {
            return new KeySet<>(this);
        }

        public final Set<K> keySet() {
            return navigableKeySet();
        }

        public NavigableSet<K> descendingKeySet() {
            return descendingMap().navigableKeySet();
        }

        public Collection<V> values() {
            return new AbstractCollection<V>() {
                public Iterator<V> iterator() {
                    return SubMap.this.iterator(ValueOf.INSTANCE);
                }

                public int size() {
                    return SubMap.this.size();
                }
            };
        }

        public Set<Map.Entry<K, V>> entrySet() {
            return new EntrySet<>(this);
        }

        public NavigableMap<K, V> descendingMap() {
            return new SubMap<>(m, fromStart, lo, loInclusive, toEnd, hi, hiInclusive, !descending);
        }

        public NavigableMap<K, V> subMap(K fromKey, boolean fromInclusive, K toKey, boolean toInclusive) {
            if (descending) {
                K t = fromKey;
                fromKey = toKey;
                toKey = t;
                boolean b = fromInclusive;
                fromInclusive = toInclusive;
                toInclusive = b;
            }
            if (!inRange(fromKey, fromInclusive)) throw new IllegalArgumentException("fromKey out of range");
            if (!inRange(toKey, toInclusive)) throw new IllegalArgumentException("toKey out of range");
            return new SubMap<>(m, false, fromKey, fromInclusive, false, toKey, toInclusive, descending);
        }

        public NavigableMap<K, V> headMap(K toKey, boolean inclusive) {
            if (!inRange(toKey, inclusive)) throw new IllegalArgumentException("toKey out of range");
            return descending ? new SubMap<>(m, false, toKey, inclusive, toEnd, hi, hiInclusive, true)
                    : new SubMap<>(m, fromStart, lo, loInclusive, false, toKey, inclusive, false);
        }

        public NavigableMap<K, V> tailMap(K fromKey, boolean inclusive) {
            if (!inRange(fromKey, inclusive)) throw new IllegalArgumentException("fromKey out of range");
            return descending ? new SubMap<>(m, fromStart, lo, loInclusive, false, fromKey, inclusive, true)
                    : new SubMap<>(m, false, fromKey, inclusive, toEnd, hi, hiInclusive, false);
        }

        public SortedMap<K, V> subMap(K fromKey, K toKey) {
            return subMap(fromKey, true, toKey, false);
        }

        public SortedMap<K, V> headMap(K toKey) {
            return headMap(toKey, false);
        }

        public SortedMap<K, V> tailMap(K fromKey) {
            return tailMap(fromKey, true);
        }
    }

    static final class EntrySet<K, V> extends AbstractSet<Map.Entry<K, V>> {
        final SubMap<K, V> s;

        EntrySet(SubMap<K, V> s) {
            this.s = s;
        }

        public Iterator<Map.Entry<K, V>> iterator() {
            return s.iterator(Itself.INSTANCE);
        }

        public int size() {
            return s.size();
        }

        public boolean isEmpty() {
            return s.isEmpty();
        }

        public boolean contains(Object o) {
            if (!(o instanceof Map.Entry<?, ?> entry)) return false;
            Object key = entry.getKey();
            if (!s.inRange(key)) return false;
            TEntry<?, ?> node = s.m.getEntry(key);
            return node != null && Objects.equals(node.getValue(), entry.getValue());
        }

        public boolean remove(Object o) {
            if (!(o instanceof Map.Entry<?, ?> entry)) return false;
            Object key = entry.getKey();
            if (!s.inRange(key)) return false;
            TEntry<K, V> node = s.m.getEntry(key);
            if (node != null && Objects.equals(node.getValue(), entry.getValue())) {
                s.m.deleteEntry(node);
                return true;
            }
            return false;
        }

        public void clear() {
            s.clear();
        }
    }

    static <K, V> Iterator<K> keyIterator(TreeMap<K, V> t, boolean descending) {
        return new EntryIterator<K, V, K>(t, descending ? t.getLastEntry() : t.getFirstEntry(), null, descending, KeyOf.INSTANCE);
    }

    // the keys of a TreeMap or of one of its ranges
    static final class KeySet<E> extends AbstractSet<E> implements NavigableSet<E> {
        private final NavigableMap<E, ?> m;

        KeySet(NavigableMap<E, ?> map) {
            m = map;
        }

        @SuppressWarnings("unchecked")
        public Iterator<E> iterator() {
            if (m instanceof TreeMap<E, ?> t) return keyIterator(t, false);
            return ((SubMap<E, ?>) m).iterator(KeyOf.INSTANCE);
        }

        @SuppressWarnings("unchecked")
        public Iterator<E> descendingIterator() {
            if (m instanceof TreeMap<E, ?> t) return keyIterator(t, true);
            return ((SubMap<E, ?>) m).descendingIterator(KeyOf.INSTANCE);
        }

        public int size() {
            return m.size();
        }

        public boolean isEmpty() {
            return m.isEmpty();
        }

        public boolean contains(Object o) {
            return m.containsKey(o);
        }

        public void clear() {
            m.clear();
        }

        public E lower(E e) {
            return m.lowerKey(e);
        }

        public E floor(E e) {
            return m.floorKey(e);
        }

        public E ceiling(E e) {
            return m.ceilingKey(e);
        }

        public E higher(E e) {
            return m.higherKey(e);
        }

        public E first() {
            return m.firstKey();
        }

        public E last() {
            return m.lastKey();
        }

        public Comparator<? super E> comparator() {
            return m.comparator();
        }

        public E pollFirst() {
            Map.Entry<E, ?> e = m.pollFirstEntry();
            return (e == null) ? null : e.getKey();
        }

        public E pollLast() {
            Map.Entry<E, ?> e = m.pollLastEntry();
            return (e == null) ? null : e.getKey();
        }

        public boolean remove(Object o) {
            int oldSize = size();
            m.remove(o);
            return size() != oldSize;
        }

        public NavigableSet<E> subSet(E fromElement, boolean fromInclusive, E toElement, boolean toInclusive) {
            return new KeySet<>(m.subMap(fromElement, fromInclusive, toElement, toInclusive));
        }

        public NavigableSet<E> headSet(E toElement, boolean inclusive) {
            return new KeySet<>(m.headMap(toElement, inclusive));
        }

        public NavigableSet<E> tailSet(E fromElement, boolean inclusive) {
            return new KeySet<>(m.tailMap(fromElement, inclusive));
        }

        public SortedSet<E> subSet(E fromElement, E toElement) {
            return subSet(fromElement, true, toElement, false);
        }

        public SortedSet<E> headSet(E toElement) {
            return headSet(toElement, false);
        }

        public SortedSet<E> tailSet(E fromElement) {
            return tailSet(fromElement, true);
        }

        public NavigableSet<E> descendingSet() {
            return new KeySet<>(m.descendingMap());
        }
    }

    // --- the tree ---

    private static final boolean RED = false;
    private static final boolean BLACK = true;

    static final class TEntry<K, V> implements Map.Entry<K, V> {
        K key;
        V value;
        TEntry<K, V> left;
        TEntry<K, V> right;
        TEntry<K, V> parent;
        boolean color = BLACK;

        TEntry(K key, V value, TEntry<K, V> parent) {
            this.key = key;
            this.value = value;
            this.parent = parent;
        }

        public K getKey() {
            return key;
        }

        public V getValue() {
            return value;
        }

        public V setValue(V value) {
            V oldValue = this.value;
            this.value = value;
            return oldValue;
        }

        public boolean equals(Object o) {
            return o instanceof Map.Entry<?, ?> e && Objects.equals(key, e.getKey()) && Objects.equals(value, e.getValue());
        }

        public int hashCode() {
            return Objects.hashCode(key) ^ Objects.hashCode(value);
        }

        public String toString() {
            return key + "=" + value;
        }
    }

    final TEntry<K, V> getFirstEntry() {
        TEntry<K, V> p = root;
        if (p != null)
            while (p.left != null) p = p.left;
        return p;
    }

    final TEntry<K, V> getLastEntry() {
        TEntry<K, V> p = root;
        if (p != null)
            while (p.right != null) p = p.right;
        return p;
    }

    static <K, V> TEntry<K, V> successor(TEntry<K, V> t) {
        if (t == null) return null;
        if (t.right != null) {
            TEntry<K, V> p = t.right;
            while (p.left != null) p = p.left;
            return p;
        }
        TEntry<K, V> p = t.parent;
        TEntry<K, V> ch = t;
        while (p != null && ch == p.right) {
            ch = p;
            p = p.parent;
        }
        return p;
    }

    static <K, V> TEntry<K, V> predecessor(TEntry<K, V> t) {
        if (t == null) return null;
        if (t.left != null) {
            TEntry<K, V> p = t.left;
            while (p.right != null) p = p.right;
            return p;
        }
        TEntry<K, V> p = t.parent;
        TEntry<K, V> ch = t;
        while (p != null && ch == p.left) {
            ch = p;
            p = p.parent;
        }
        return p;
    }

    static <K, V> Map.Entry<K, V> exportEntry(TEntry<K, V> e) {
        return (e == null) ? null : new AbstractMap.SimpleImmutableEntry<>(e);
    }

    static <K, V> K keyOrNull(TEntry<K, V> e) {
        return (e == null) ? null : e.key;
    }

    static <K> K key(TEntry<K, ?> e) {
        if (e == null) throw new NoSuchElementException();
        return e.key;
    }

    private static <K, V> boolean colorOf(TEntry<K, V> p) {
        return (p == null ? BLACK : p.color);
    }

    private static <K, V> TEntry<K, V> parentOf(TEntry<K, V> p) {
        return (p == null ? null : p.parent);
    }

    private static <K, V> void setColor(TEntry<K, V> p, boolean c) {
        if (p != null) p.color = c;
    }

    private static <K, V> TEntry<K, V> leftOf(TEntry<K, V> p) {
        return (p == null) ? null : p.left;
    }

    private static <K, V> TEntry<K, V> rightOf(TEntry<K, V> p) {
        return (p == null) ? null : p.right;
    }

    private void rotateLeft(TEntry<K, V> p) {
        if (p != null) {
            TEntry<K, V> r = p.right;
            p.right = r.left;
            if (r.left != null) r.left.parent = p;
            r.parent = p.parent;
            if (p.parent == null) root = r;
            else if (p.parent.left == p) p.parent.left = r;
            else p.parent.right = r;
            r.left = p;
            p.parent = r;
        }
    }

    private void rotateRight(TEntry<K, V> p) {
        if (p != null) {
            TEntry<K, V> l = p.left;
            p.left = l.right;
            if (l.right != null) l.right.parent = p;
            l.parent = p.parent;
            if (p.parent == null) root = l;
            else if (p.parent.right == p) p.parent.right = l;
            else p.parent.left = l;
            l.right = p;
            p.parent = l;
        }
    }

    private void fixAfterInsertion(TEntry<K, V> x) {
        x.color = RED;
        while (x != null && x != root && x.parent.color == RED) {
            if (parentOf(x) == leftOf(parentOf(parentOf(x)))) {
                TEntry<K, V> y = rightOf(parentOf(parentOf(x)));
                if (colorOf(y) == RED) {
                    setColor(parentOf(x), BLACK);
                    setColor(y, BLACK);
                    setColor(parentOf(parentOf(x)), RED);
                    x = parentOf(parentOf(x));
                } else {
                    if (x == rightOf(parentOf(x))) {
                        x = parentOf(x);
                        rotateLeft(x);
                    }
                    setColor(parentOf(x), BLACK);
                    setColor(parentOf(parentOf(x)), RED);
                    rotateRight(parentOf(parentOf(x)));
                }
            } else {
                TEntry<K, V> y = leftOf(parentOf(parentOf(x)));
                if (colorOf(y) == RED) {
                    setColor(parentOf(x), BLACK);
                    setColor(y, BLACK);
                    setColor(parentOf(parentOf(x)), RED);
                    x = parentOf(parentOf(x));
                } else {
                    if (x == leftOf(parentOf(x))) {
                        x = parentOf(x);
                        rotateRight(x);
                    }
                    setColor(parentOf(x), BLACK);
                    setColor(parentOf(parentOf(x)), RED);
                    rotateLeft(parentOf(parentOf(x)));
                }
            }
        }
        root.color = BLACK;
    }

    void deleteEntry(TEntry<K, V> p) {
        modCount++;
        size--;
        if (p.left != null && p.right != null) {
            TEntry<K, V> s = successor(p);
            p.key = s.key;
            p.value = s.value;
            p = s;
        }
        TEntry<K, V> replacement = (p.left != null ? p.left : p.right);
        if (replacement != null) {
            replacement.parent = p.parent;
            if (p.parent == null) root = replacement;
            else if (p == p.parent.left) p.parent.left = replacement;
            else p.parent.right = replacement;
            p.left = p.right = p.parent = null;
            if (p.color == BLACK) fixAfterDeletion(replacement);
        } else if (p.parent == null) {
            root = null;
        } else {
            if (p.color == BLACK) fixAfterDeletion(p);
            if (p.parent != null) {
                if (p == p.parent.left) p.parent.left = null;
                else if (p == p.parent.right) p.parent.right = null;
                p.parent = null;
            }
        }
    }

    private void fixAfterDeletion(TEntry<K, V> x) {
        while (x != root && colorOf(x) == BLACK) {
            if (x == leftOf(parentOf(x))) {
                TEntry<K, V> sib = rightOf(parentOf(x));
                if (colorOf(sib) == RED) {
                    setColor(sib, BLACK);
                    setColor(parentOf(x), RED);
                    rotateLeft(parentOf(x));
                    sib = rightOf(parentOf(x));
                }
                if (colorOf(leftOf(sib)) == BLACK && colorOf(rightOf(sib)) == BLACK) {
                    setColor(sib, RED);
                    x = parentOf(x);
                } else {
                    if (colorOf(rightOf(sib)) == BLACK) {
                        setColor(leftOf(sib), BLACK);
                        setColor(sib, RED);
                        rotateRight(sib);
                        sib = rightOf(parentOf(x));
                    }
                    setColor(sib, colorOf(parentOf(x)));
                    setColor(parentOf(x), BLACK);
                    setColor(rightOf(sib), BLACK);
                    rotateLeft(parentOf(x));
                    x = root;
                }
            } else {
                TEntry<K, V> sib = leftOf(parentOf(x));
                if (colorOf(sib) == RED) {
                    setColor(sib, BLACK);
                    setColor(parentOf(x), RED);
                    rotateRight(parentOf(x));
                    sib = leftOf(parentOf(x));
                }
                if (colorOf(rightOf(sib)) == BLACK && colorOf(leftOf(sib)) == BLACK) {
                    setColor(sib, RED);
                    x = parentOf(x);
                } else {
                    if (colorOf(leftOf(sib)) == BLACK) {
                        setColor(rightOf(sib), BLACK);
                        setColor(sib, RED);
                        rotateLeft(sib);
                        sib = leftOf(parentOf(x));
                    }
                    setColor(sib, colorOf(parentOf(x)));
                    setColor(parentOf(x), BLACK);
                    setColor(leftOf(sib), BLACK);
                    rotateRight(parentOf(x));
                    x = root;
                }
            }
        }
        setColor(x, BLACK);
    }
}
