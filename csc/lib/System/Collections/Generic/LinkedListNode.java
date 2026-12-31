package System.Collections.Generic;

public final class LinkedListNode<T> {
    T value;
    LinkedListNode<T> next, prev;
    LinkedList<T> list;

    public LinkedListNode(T value) { this.value = value; }
    public T get_Value() { return value; }
    public void set_Value(T v) { value = v; }
    public LinkedListNode<T> get_Next() { return next; }
    public LinkedListNode<T> get_Previous() { return prev; }
    public LinkedList<T> get_List() { return list; }
}
