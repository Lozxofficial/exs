package java.util;

// List.reversed(): a view of a list in reverse order.
class ReverseOrderListView<E> extends AbstractList<E> {
    private final List<E> base;

    ReverseOrderListView(List<E> base) {
        this.base = base;
    }

    private int at(int index) {
        Objects.checkIndex(index, base.size());
        return base.size() - 1 - index;
    }

    public E get(int index) {
        return base.get(at(index));
    }

    public E set(int index, E element) {
        return base.set(at(index), element);
    }

    public void add(int index, E element) {
        Objects.checkIndex(index, base.size() + 1);
        base.add(base.size() - index, element);
    }

    public E remove(int index) {
        return base.remove(at(index));
    }

    public int size() {
        return base.size();
    }

    public List<E> reversed() {
        return base;
    }
}
