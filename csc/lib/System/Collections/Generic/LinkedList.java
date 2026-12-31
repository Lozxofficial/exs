package System.Collections.Generic;

import java.util.Iterator;

public class LinkedList<T> implements ICollection<T> {
    LinkedListNode<T> head, tail;
    int count;

    public LinkedList() {}
    public LinkedList(Iterable<T> items) { for (T t : items) AddLast(t); }

    public int get_Count() { return count; }
    public LinkedListNode<T> get_First() { return head; }
    public LinkedListNode<T> get_Last() { return tail; }

    public LinkedListNode<T> AddLast(T v) {
        LinkedListNode<T> n = new LinkedListNode<>(v);
        n.list = this;
        n.prev = tail;
        if (tail != null) tail.next = n;
        else head = n;
        tail = n;
        count++;
        return n;
    }

    public LinkedListNode<T> AddFirst(T v) {
        LinkedListNode<T> n = new LinkedListNode<>(v);
        n.list = this;
        n.next = head;
        if (head != null) head.prev = n;
        else tail = n;
        head = n;
        count++;
        return n;
    }

    public LinkedListNode<T> AddAfter(LinkedListNode<T> at, T v) {
        if (at == tail) return AddLast(v);
        LinkedListNode<T> n = new LinkedListNode<>(v);
        n.list = this;
        n.prev = at;
        n.next = at.next;
        at.next.prev = n;
        at.next = n;
        count++;
        return n;
    }

    public LinkedListNode<T> AddBefore(LinkedListNode<T> at, T v) {
        if (at == head) return AddFirst(v);
        return AddAfter(at.prev, v);
    }

    public void Add(T v) { AddLast(v); }

    public void Remove(LinkedListNode<T> n) {
        if (n.prev != null) n.prev.next = n.next;
        else head = n.next;
        if (n.next != null) n.next.prev = n.prev;
        else tail = n.prev;
        n.list = null;
        count--;
    }

    public boolean Remove(T v) {
        LinkedListNode<T> n = Find(v);
        if (n == null) return false;
        Remove(n);
        return true;
    }

    public void RemoveFirst() {
        if (head == null) throw new IllegalStateException("The LinkedList is empty.");
        Remove(head);
    }

    public void RemoveLast() {
        if (tail == null) throw new IllegalStateException("The LinkedList is empty.");
        Remove(tail);
    }

    public LinkedListNode<T> Find(T v) {
        for (LinkedListNode<T> n = head; n != null; n = n.next)
            if (java.util.Objects.equals(n.value, v)) return n;
        return null;
    }

    public boolean Contains(T v) { return Find(v) != null; }

    public void Clear() {
        head = tail = null;
        count = 0;
    }

    public Iterator<T> iterator() {
        return new Iterator<T>() {
            LinkedListNode<T> n = head;
            public boolean hasNext() { return n != null; }
            public T next() {
                T v = n.value;
                n = n.next;
                return v;
            }
        };
    }
}
