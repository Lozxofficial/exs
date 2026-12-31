package System.Collections.Generic;

import java.util.TreeSet;

public class SortedSet<T> extends HashSet<T> {
    public SortedSet() { super(new TreeSet<T>(Comparers.natural())); }
    public SortedSet(Iterable<T> items) {
        this();
        for (T t : items) s.add(t);
    }
    public SortedSet(java.util.Comparator<T> c) { super(new TreeSet<T>(Comparers.of(c))); }

    @SuppressWarnings("unchecked")
    public T get_Min() { return s.isEmpty() ? null : ((TreeSet<T>) s).first(); }
    @SuppressWarnings("unchecked")
    public T get_Max() { return s.isEmpty() ? null : ((TreeSet<T>) s).last(); }
}
