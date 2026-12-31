package System.Collections.Generic;

import java.util.ArrayDeque;
import java.util.Iterator;
import System.*;

public class Queue<T> implements IReadOnlyCollection<T> {
    final ArrayDeque<Object> q = new ArrayDeque<>();
    static final Object NULL = new Object();

    public Queue() {}
    public Queue(int capacity) {}
    public Queue(Iterable<T> items) { for (T t : items) Enqueue(t); }

    public int get_Count() { return q.size(); }
    public void Enqueue(T v) { q.addLast(v == null ? NULL : v); }

    @SuppressWarnings("unchecked")
    static <T> T un(Object o) { return o == NULL ? null : (T) o; }

    public T Dequeue() {
        if (q.isEmpty()) throw new IllegalStateException("Queue empty.");
        return un(q.removeFirst());
    }
    public T Peek() {
        if (q.isEmpty()) throw new IllegalStateException("Queue empty.");
        return un(q.peekFirst());
    }
    public boolean TryDequeue(T[] out) {
        if (q.isEmpty()) return false;
        out[0] = un(q.removeFirst());
        return true;
    }
    public boolean TryPeek(T[] out) {
        if (q.isEmpty()) return false;
        out[0] = un(q.peekFirst());
        return true;
    }
    public boolean Contains(T v) { return q.contains(v == null ? NULL : v); }
    public void Clear() { q.clear(); }

    @SuppressWarnings("unchecked")
    public T[] ToArray() {
        Object[] a = q.toArray();
        for (int i = 0; i < a.length; i++) a[i] = un(a[i]);
        return (T[]) a;
    }

    public Iterator<T> iterator() {
        final Iterator<Object> it = q.iterator();
        return new Iterator<T>() {
            public boolean hasNext() { return it.hasNext(); }
            public T next() { return un(it.next()); }
        };
    }
}
