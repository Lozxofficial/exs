package java.util.concurrent;

import java.util.ArrayList;
import java.util.Collection;

// One thread runs at a time on exs: an ArrayList.
public class CopyOnWriteArrayList<E> extends ArrayList<E> {
    public CopyOnWriteArrayList() {}

    public CopyOnWriteArrayList(Collection<? extends E> c) {
        super(c);
    }

    public CopyOnWriteArrayList(E[] toCopyIn) {
        super(java.util.Arrays.asList(toCopyIn));
    }

    public boolean addIfAbsent(E e) {
        if (contains(e)) return false;
        return add(e);
    }
}
