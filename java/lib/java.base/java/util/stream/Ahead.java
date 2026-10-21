package java.util.stream;

import java.util.Iterator;
import java.util.NoSuchElementException;

// an iterator that computes its next element when asked whether there is one
abstract class Ahead<T> implements Iterator<T> {
    T item;
    private int state; // 0 unknown, 1 ready, 2 done

    // sets item and returns true, or returns false at the end
    abstract boolean compute();

    public boolean hasNext() {
        if (state == 0) state = compute() ? 1 : 2;
        return state == 1;
    }

    public T next() {
        if (!hasNext()) throw new NoSuchElementException();
        state = 0;
        T t = item;
        item = null;
        return t;
    }
}
