package System.Collections.Generic;

import java.util.ArrayDeque;
import java.util.Iterator;
import System.*;

public class Stack<T> implements IReadOnlyCollection<T> {
    final ArrayDeque<Object> q = new ArrayDeque<>();

    public Stack() {}
    public Stack(int capacity) {}
    public Stack(Iterable<T> items) { for (T t : items) Push(t); }

    public int get_Count() { return q.size(); }
    public void Push(T v) { q.addFirst(v == null ? Queue.NULL : v); }
    public T Pop() {
        if (q.isEmpty()) throw new IllegalStateException("Stack empty.");
        return Queue.un(q.removeFirst());
    }
    public T Peek() {
        if (q.isEmpty()) throw new IllegalStateException("Stack empty.");
        return Queue.un(q.peekFirst());
    }
    public boolean TryPop(T[] out) {
        if (q.isEmpty()) return false;
        out[0] = Queue.un(q.removeFirst());
        return true;
    }
    public boolean TryPeek(T[] out) {
        if (q.isEmpty()) return false;
        out[0] = Queue.un(q.peekFirst());
        return true;
    }
    public boolean Contains(T v) { return q.contains(v == null ? Queue.NULL : v); }
    public void Clear() { q.clear(); }

    @SuppressWarnings("unchecked")
    public T[] ToArray() {
        Object[] a = q.toArray();
        for (int i = 0; i < a.length; i++) a[i] = Queue.un(a[i]);
        return (T[]) a;
    }

    public Iterator<T> iterator() {
        final Iterator<Object> it = q.iterator();
        return new Iterator<T>() {
            public boolean hasNext() { return it.hasNext(); }
            public T next() { return Queue.un(it.next()); }
        };
    }
}
