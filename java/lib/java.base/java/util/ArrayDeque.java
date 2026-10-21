package java.util;

import java.util.function.Consumer;
import java.util.function.Predicate;

public class ArrayDeque<E> extends AbstractCollection<E> implements Deque<E>, Cloneable, java.io.Serializable {
    transient Object[] elements;
    transient int head;
    transient int tail; // the next free slot
    transient int size;

    public ArrayDeque() {
        elements = new Object[16 + 1];
    }

    public ArrayDeque(int numElements) {
        elements = new Object[(numElements < 1) ? 1 : (numElements == Integer.MAX_VALUE) ? Integer.MAX_VALUE : numElements + 1];
    }

    public ArrayDeque(Collection<? extends E> c) {
        this(c.size());
        for (E e : c) addLast(e);
    }

    private int inc(int i) {
        return ++i >= elements.length ? 0 : i;
    }

    private int dec(int i) {
        return --i < 0 ? elements.length - 1 : i;
    }

    private void grow() {
        int old = elements.length;
        int cap = old < 64 ? old + old + 2 : old + (old >> 1);
        Object[] a = new Object[cap];
        for (int i = 0, j = head; i < size; i++, j = inc(j)) a[i] = elements[j];
        elements = a;
        head = 0;
        tail = size;
    }

    public void addFirst(E e) {
        if (e == null) throw new NullPointerException();
        if (size + 1 >= elements.length) grow();
        head = dec(head);
        elements[head] = e;
        size++;
    }

    public void addLast(E e) {
        if (e == null) throw new NullPointerException();
        if (size + 1 >= elements.length) grow();
        elements[tail] = e;
        tail = inc(tail);
        size++;
    }

    public boolean addAll(Collection<? extends E> c) {
        boolean changed = false;
        for (E e : c) {
            addLast(e);
            changed = true;
        }
        return changed;
    }

    public boolean offerFirst(E e) {
        addFirst(e);
        return true;
    }

    public boolean offerLast(E e) {
        addLast(e);
        return true;
    }

    public E removeFirst() {
        E e = pollFirst();
        if (e == null) throw new NoSuchElementException();
        return e;
    }

    public E removeLast() {
        E e = pollLast();
        if (e == null) throw new NoSuchElementException();
        return e;
    }

    @SuppressWarnings("unchecked")
    public E pollFirst() {
        if (size == 0) return null;
        E e = (E) elements[head];
        elements[head] = null;
        head = inc(head);
        size--;
        return e;
    }

    @SuppressWarnings("unchecked")
    public E pollLast() {
        if (size == 0) return null;
        tail = dec(tail);
        E e = (E) elements[tail];
        elements[tail] = null;
        size--;
        return e;
    }

    public E getFirst() {
        E e = peekFirst();
        if (e == null) throw new NoSuchElementException();
        return e;
    }

    public E getLast() {
        E e = peekLast();
        if (e == null) throw new NoSuchElementException();
        return e;
    }

    @SuppressWarnings("unchecked")
    public E peekFirst() {
        return size == 0 ? null : (E) elements[head];
    }

    @SuppressWarnings("unchecked")
    public E peekLast() {
        return size == 0 ? null : (E) elements[dec(tail)];
    }

    public boolean removeFirstOccurrence(Object o) {
        if (o != null) {
            for (int i = 0, j = head; i < size; i++, j = inc(j)) {
                if (o.equals(elements[j])) {
                    delete(i);
                    return true;
                }
            }
        }
        return false;
    }

    public boolean removeLastOccurrence(Object o) {
        if (o != null) {
            for (int i = size - 1; i >= 0; i--) {
                if (o.equals(elements[(head + i) % elements.length])) {
                    delete(i);
                    return true;
                }
            }
        }
        return false;
    }

    // removes the i'th element from the front
    void delete(int i) {
        int n = elements.length;
        for (int k = i; k < size - 1; k++) elements[(head + k) % n] = elements[(head + k + 1) % n];
        tail = dec(tail);
        elements[tail] = null;
        size--;
    }

    public boolean add(E e) {
        addLast(e);
        return true;
    }

    public boolean offer(E e) {
        return offerLast(e);
    }

    public E remove() {
        return removeFirst();
    }

    public E poll() {
        return pollFirst();
    }

    public E element() {
        return getFirst();
    }

    public E peek() {
        return peekFirst();
    }

    public void push(E e) {
        addFirst(e);
    }

    public E pop() {
        return removeFirst();
    }

    public int size() {
        return size;
    }

    public boolean isEmpty() {
        return size == 0;
    }

    public Iterator<E> iterator() {
        return new DeqIterator(false);
    }

    public Iterator<E> descendingIterator() {
        return new DeqIterator(true);
    }

    private class DeqIterator implements Iterator<E> {
        final boolean descending;
        int index; // from the front
        int remaining;
        int lastRet = -1;

        DeqIterator(boolean descending) {
            this.descending = descending;
            remaining = size;
            index = descending ? size - 1 : 0;
        }

        public boolean hasNext() {
            return remaining > 0;
        }

        @SuppressWarnings("unchecked")
        public E next() {
            if (remaining <= 0) throw new NoSuchElementException();
            if (index < 0 || index >= size) throw new ConcurrentModificationException();
            E e = (E) elements[(head + index) % elements.length];
            lastRet = index;
            index += descending ? -1 : 1;
            remaining--;
            return e;
        }

        public void remove() {
            if (lastRet < 0) throw new IllegalStateException();
            delete(lastRet);
            if (!descending) index--;
            lastRet = -1;
        }
    }

    public boolean contains(Object o) {
        if (o != null)
            for (int i = 0, j = head; i < size; i++, j = inc(j))
                if (o.equals(elements[j])) return true;
        return false;
    }

    public boolean remove(Object o) {
        return removeFirstOccurrence(o);
    }

    public void clear() {
        for (int i = 0; i < elements.length; i++) elements[i] = null;
        head = tail = size = 0;
    }

    public Object[] toArray() {
        Object[] a = new Object[size];
        for (int i = 0, j = head; i < size; i++, j = inc(j)) a[i] = elements[j];
        return a;
    }

    @SuppressWarnings("unchecked")
    public void forEach(Consumer<? super E> action) {
        Objects.requireNonNull(action);
        for (int i = 0, j = head; i < size; i++, j = inc(j)) action.accept((E) elements[j]);
    }

    public boolean removeIf(Predicate<? super E> filter) {
        Objects.requireNonNull(filter);
        Object[] a = toArray();
        boolean removed = false;
        clear();
        for (Object o : a) {
            @SuppressWarnings("unchecked")
            E e = (E) o;
            if (filter.test(e)) removed = true;
            else addLast(e);
        }
        return removed;
    }

    @SuppressWarnings("unchecked")
    public ArrayDeque<E> clone() {
        try {
            ArrayDeque<E> result = (ArrayDeque<E>) super.clone();
            result.elements = Arrays.copyOf(elements, elements.length);
            return result;
        } catch (CloneNotSupportedException e) {
            throw new AssertionError();
        }
    }
}
