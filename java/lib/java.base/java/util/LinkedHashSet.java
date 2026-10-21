package java.util;

public class LinkedHashSet<E> extends HashSet<E> implements SequencedSet<E>, Cloneable, java.io.Serializable {
    public LinkedHashSet(int initialCapacity, float loadFactor) {
        super(initialCapacity, loadFactor, true);
    }

    public LinkedHashSet(int initialCapacity) {
        super(initialCapacity, .75f, true);
    }

    public LinkedHashSet() {
        super(16, .75f, true);
    }

    public LinkedHashSet(Collection<? extends E> c) {
        super(HashMap.calculateHashMapCapacity(Math.max(c.size(), 12)), .75f, true);
        addAll(c);
    }

    public static <T> LinkedHashSet<T> newLinkedHashSet(int numElements) {
        if (numElements < 0) throw new IllegalArgumentException("Negative number of elements: " + numElements);
        return new LinkedHashSet<>(HashMap.calculateHashMapCapacity(numElements));
    }

    @SuppressWarnings("unchecked")
    LinkedHashMap<E, Object> map() {
        return (LinkedHashMap<E, Object>) map;
    }

    public void addFirst(E e) {
        map().putFirst(e, PRESENT);
    }

    public void addLast(E e) {
        map().putLast(e, PRESENT);
    }

    public E getFirst() {
        return map().sequencedKeySet().getFirst();
    }

    public E getLast() {
        return map().sequencedKeySet().getLast();
    }

    public E removeFirst() {
        return map().sequencedKeySet().removeFirst();
    }

    public E removeLast() {
        return map().sequencedKeySet().removeLast();
    }

    public SequencedSet<E> reversed() {
        return new Reversed();
    }

    private final class Reversed extends AbstractSet<E> implements SequencedSet<E> {
        public Iterator<E> iterator() {
            return map().sequencedKeySet().reversed().iterator();
        }

        public int size() {
            return LinkedHashSet.this.size();
        }

        public boolean contains(Object o) {
            return LinkedHashSet.this.contains(o);
        }

        public boolean add(E e) {
            return LinkedHashSet.this.add(e);
        }

        public boolean remove(Object o) {
            return LinkedHashSet.this.remove(o);
        }

        public SequencedSet<E> reversed() {
            return LinkedHashSet.this;
        }
    }
}
