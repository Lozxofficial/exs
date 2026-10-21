package java.util;

// A bit vector over the enum's constants, iterated in ordinal order.
public abstract class EnumSet<E extends Enum<E>> extends AbstractSet<E> implements Cloneable, java.io.Serializable {
    final Class<E> elementType;
    final Enum<?>[] universe;

    EnumSet(Class<E> elementType, Enum<?>[] universe) {
        this.elementType = elementType;
        this.universe = universe;
    }

    public static <E extends Enum<E>> EnumSet<E> noneOf(Class<E> elementType) {
        Enum<?>[] universe = getUniverse(elementType);
        if (universe == null) throw new ClassCastException(elementType + " not an enum");
        return new RegularEnumSet<>(elementType, universe);
    }

    public static <E extends Enum<E>> EnumSet<E> allOf(Class<E> elementType) {
        EnumSet<E> result = noneOf(elementType);
        result.addAll();
        return result;
    }

    abstract void addAll();

    public static <E extends Enum<E>> EnumSet<E> copyOf(EnumSet<E> s) {
        return s.clone();
    }

    public static <E extends Enum<E>> EnumSet<E> copyOf(Collection<E> c) {
        if (c instanceof EnumSet<E> es) return es.clone();
        if (c.isEmpty()) throw new IllegalArgumentException("Collection is empty");
        Iterator<E> i = c.iterator();
        E first = i.next();
        EnumSet<E> result = EnumSet.of(first);
        while (i.hasNext()) result.add(i.next());
        return result;
    }

    public static <E extends Enum<E>> EnumSet<E> complementOf(EnumSet<E> s) {
        EnumSet<E> result = copyOf(s);
        result.complement();
        return result;
    }

    abstract void complement();

    public static <E extends Enum<E>> EnumSet<E> of(E e) {
        EnumSet<E> result = noneOf(e.getDeclaringClass());
        result.add(e);
        return result;
    }

    public static <E extends Enum<E>> EnumSet<E> of(E e1, E e2) {
        EnumSet<E> result = noneOf(e1.getDeclaringClass());
        result.add(e1);
        result.add(e2);
        return result;
    }

    public static <E extends Enum<E>> EnumSet<E> of(E e1, E e2, E e3) {
        EnumSet<E> result = noneOf(e1.getDeclaringClass());
        result.add(e1);
        result.add(e2);
        result.add(e3);
        return result;
    }

    public static <E extends Enum<E>> EnumSet<E> of(E e1, E e2, E e3, E e4) {
        EnumSet<E> result = noneOf(e1.getDeclaringClass());
        result.add(e1);
        result.add(e2);
        result.add(e3);
        result.add(e4);
        return result;
    }

    public static <E extends Enum<E>> EnumSet<E> of(E e1, E e2, E e3, E e4, E e5) {
        EnumSet<E> result = noneOf(e1.getDeclaringClass());
        result.add(e1);
        result.add(e2);
        result.add(e3);
        result.add(e4);
        result.add(e5);
        return result;
    }

    @SafeVarargs
    public static <E extends Enum<E>> EnumSet<E> of(E first, E... rest) {
        EnumSet<E> result = noneOf(first.getDeclaringClass());
        result.add(first);
        for (E e : rest) result.add(e);
        return result;
    }

    public static <E extends Enum<E>> EnumSet<E> range(E from, E to) {
        if (from.compareTo(to) > 0) throw new IllegalArgumentException(from + " > " + to);
        EnumSet<E> result = noneOf(from.getDeclaringClass());
        result.addRange(from, to);
        return result;
    }

    abstract void addRange(E from, E to);

    @SuppressWarnings("unchecked")
    public EnumSet<E> clone() {
        try {
            return (EnumSet<E>) super.clone();
        } catch (CloneNotSupportedException e) {
            throw new AssertionError(e);
        }
    }

    final void typeCheck(E e) {
        Class<?> eClass = e.getClass();
        if (eClass != elementType && eClass.getSuperclass() != elementType) throw new ClassCastException(eClass + " != " + elementType);
    }

    static <E extends Enum<E>> Enum<?>[] getUniverse(Class<E> elementType) {
        return elementType.getEnumConstants();
    }

    static final class RegularEnumSet<E extends Enum<E>> extends EnumSet<E> {
        private long[] elements;

        RegularEnumSet(Class<E> elementType, Enum<?>[] universe) {
            super(elementType, universe);
            elements = new long[(universe.length + 63) >>> 6];
        }

        void addRange(E from, E to) {
            for (int i = from.ordinal(); i <= to.ordinal(); i++) elements[i >>> 6] |= 1L << i;
        }

        void addAll() {
            for (int i = 0; i < universe.length; i++) elements[i >>> 6] |= 1L << i;
        }

        void complement() {
            for (int i = 0; i < elements.length; i++) elements[i] = ~elements[i];
            if (universe.length % 64 != 0) elements[elements.length - 1] &= -1L >>> -universe.length;
            if (universe.length == 0) elements = new long[0];
        }

        public Iterator<E> iterator() {
            return new Iterator<E>() {
                int next = advance(0);
                int last = -1;

                int advance(int from) {
                    for (int i = from; i < universe.length; i++)
                        if ((elements[i >>> 6] & (1L << i)) != 0) return i;
                    return -1;
                }

                public boolean hasNext() {
                    return next >= 0;
                }

                @SuppressWarnings("unchecked")
                public E next() {
                    if (next < 0) throw new NoSuchElementException();
                    last = next;
                    next = advance(next + 1);
                    return (E) universe[last];
                }

                public void remove() {
                    if (last < 0) throw new IllegalStateException();
                    elements[last >>> 6] &= ~(1L << last);
                    last = -1;
                }
            };
        }

        public int size() {
            int n = 0;
            for (long e : elements) n += Long.bitCount(e);
            return n;
        }

        public boolean isEmpty() {
            for (long e : elements)
                if (e != 0) return false;
            return true;
        }

        private int ordinalOf(Object e) {
            if (e == null) return -1;
            if (!(e instanceof Enum<?> en)) return -1;
            Class<?> c = e.getClass();
            if (c != elementType && c.getSuperclass() != elementType) return -1;
            return en.ordinal();
        }

        public boolean contains(Object e) {
            int o = ordinalOf(e);
            return o >= 0 && (elements[o >>> 6] & (1L << o)) != 0;
        }

        public boolean add(E e) {
            typeCheck(e);
            int o = e.ordinal();
            long old = elements[o >>> 6];
            elements[o >>> 6] |= 1L << o;
            return elements[o >>> 6] != old;
        }

        public boolean remove(Object e) {
            int o = ordinalOf(e);
            if (o < 0) return false;
            long old = elements[o >>> 6];
            elements[o >>> 6] &= ~(1L << o);
            return elements[o >>> 6] != old;
        }

        public void clear() {
            for (int i = 0; i < elements.length; i++) elements[i] = 0;
        }

        public RegularEnumSet<E> clone() {
            RegularEnumSet<E> r = (RegularEnumSet<E>) super.clone();
            r.elements = elements.clone();
            return r;
        }
    }
}
